#!/usr/bin/env bash
# 插件 UI（input）的 TUI 端到端冒烟：tmux + mock provider + fake plugin。
#
# 前提：已构建 build/pith 与 build/tests/fake_plugin。
# 用法：./scripts/smoke_plugin_ui_tmux.sh [pith] [fake_plugin]

set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
pith="${1:-$root/build/pith}"
fake_plugin="${2:-$root/build/tests/fake_plugin}"
session="pith-plugin-ui-$$"
tmp="$(mktemp -d "${TMPDIR:-/tmp}/pith-plugin-ui-XXXXXX")"
port_file="$tmp/port"
server_pid=""

cleanup() {
  tmux kill-session -t "$session" >/dev/null 2>&1 || true
  if [[ -n "$server_pid" ]]; then
    kill "$server_pid" >/dev/null 2>&1 || true
  fi
  rm -rf "$tmp"
}
trap cleanup EXIT

if [[ ! -x "$pith" || ! -x "$fake_plugin" ]]; then
  echo "缺少构建产物: $pith / $fake_plugin" >&2
  exit 2
fi
if ! command -v tmux >/dev/null 2>&1; then
  echo "需要 tmux" >&2
  exit 2
fi

agent="$tmp/agent"
mkdir -p "$agent/plugins/demo"
cat > "$agent/plugins/demo/pith-plugin.json" <<JSON
{
  "name": "demo",
  "version": "1.0.0",
  "apiVersion": 1,
  "command": "$fake_plugin",
  "capabilities": ["tool", "ui"],
  "tools": [
    {"name": "ask_ui", "description": "Ask UI", "parameters": {"type": "object"}}
  ]
}
JSON

cat > "$tmp/mock.py" <<'PY'
import json, sys, http.server
port_file = sys.argv[1]
count = 0

class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass
    def do_POST(self):
        global count
        length = int(self.headers.get("Content-Length", "0"))
        self.rfile.read(length)
        count += 1
        if count == 1:
            chunks = [
                'data: {"choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"id":"call_1","type":"function","function":{"name":"ask_ui","arguments":"{}"}}]},"finish_reason":null}]}',
                'data: {"choices":[{"index":0,"delta":{},"finish_reason":"tool_calls"}]}',
                'data: [DONE]',
            ]
        else:
            chunks = [
                'data: {"choices":[{"index":0,"delta":{"content":"FINAL ok"},"finish_reason":null}]}',
                'data: {"choices":[{"index":0,"delta":{},"finish_reason":"stop"}]}',
                'data: [DONE]',
            ]
        body = ("\n\n".join(chunks) + "\n\n").encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)

server = http.server.HTTPServer(("127.0.0.1", 0), Handler)
with open(port_file, "w") as f:
    f.write(str(server.server_port))
server.serve_forever()
PY

python3 "$tmp/mock.py" "$port_file" &
server_pid=$!
for _ in $(seq 1 50); do
  [[ -s "$port_file" ]] && break
  sleep 0.1
done
port="$(cat "$port_file")"

cd "$root"
tmux new-session -d -s "$session" -x 120 -y 40 \
  "env PITH_AGENT_DIR='$agent' DEEPSEEK_API_KEY=test ./build/pith --mode tui --tui-mode regular --no-approve --no-mcp --no-skills --no-context-files --thinking off --provider deepseek --model deepseek-flash --base-url http://127.0.0.1:$port --api openai"

for _ in $(seq 1 100); do
  tmux capture-pane -p -t "$session" | grep -q "Ctrl-D" && break
  sleep 0.1
done
tmux send-keys -t "$session" "run ask_ui" Enter

for _ in $(seq 1 200); do
  capture="$(tmux capture-pane -p -t "$session")"
  if grep -q "plugin input" <<<"$capture"; then
    break
  fi
  sleep 0.1
done

capture="$(tmux capture-pane -p -t "$session")"
if ! grep -q "plugin input" <<<"$capture"; then
  echo "未出现插件 input 提示" >&2
  echo "$capture" >&2
  exit 1
fi

tmux send-keys -t "$session" "hello" Enter
for _ in $(seq 1 200); do
  capture="$(tmux capture-pane -p -t "$session")"
  if grep -q "FINAL ok" <<<"$capture"; then
    break
  fi
  sleep 0.1
done

if ! grep -q "FINAL ok" <<<"$capture"; then
  echo "未收到最终回复" >&2
  echo "$capture" >&2
  exit 1
fi
echo "tui plugin ui: ok"
