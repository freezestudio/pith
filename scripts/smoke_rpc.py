#!/usr/bin/env python3
"""RPC 冒烟：起一个本地 OpenAI 兼容 SSE server，用真实 pith 进程跑一轮。

用法：
    python scripts/smoke_rpc.py [--pith build-win/RelWithDebInfo/pith.exe]

覆盖：进程启动、models.json 解析、HTTP provider、SSE、RPC JSONL 事件、
get_last_assistant_text 与 stdin EOF 退出。Linux/macOS 同样可用。
"""

import argparse
import http.server
import json
import os
import queue
import subprocess
import sys
import tempfile
import threading
import time


class Handler(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        self.rfile.read(length)
        chunks = [
            {"id": "1", "object": "chat.completion.chunk", "model": "fake-model",
             "choices": [{"index": 0, "delta": {"role": "assistant", "content": ""},
                          "finish_reason": None}]},
            {"id": "1", "object": "chat.completion.chunk", "model": "fake-model",
             "choices": [{"index": 0, "delta": {"content": "RPC-OK"},
                          "finish_reason": None}]},
            {"id": "1", "object": "chat.completion.chunk", "model": "fake-model",
             "choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}],
             "usage": {"prompt_tokens": 3, "completion_tokens": 2, "total_tokens": 5}},
        ]
        body = "".join("data: " + json.dumps(chunk, ensure_ascii=False) + "\n\n"
                       for chunk in chunks) + "data: [DONE]\n\n"
        data = body.encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(data)
        self.wfile.flush()

    def log_message(self, *args):
        pass


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--pith", default=None)
    parser.add_argument("--timeout", type=float, default=20.0)
    args = parser.parse_args()

    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    pith = args.pith
    if pith is None:
        for candidate in (
            os.path.join(root, "build-win", "RelWithDebInfo", "pith.exe"),
            os.path.join(root, "build", "pith"),
            os.path.join(root, "build", "pith.exe"),
        ):
            if os.path.isfile(candidate):
                pith = candidate
                break
    if pith is None or not os.path.isfile(pith):
        print("SKIP: 找不到 pith 可执行文件")
        return 0

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    port = server.server_address[1]
    threading.Thread(target=server.serve_forever, daemon=True).start()

    agent_dir = tempfile.mkdtemp(prefix="pith-rpc-中文 空格-")
    with open(os.path.join(agent_dir, "models.json"), "w", encoding="utf-8") as out:
        json.dump({
            "providers": {
                "fake": {
                    "baseUrl": f"http://127.0.0.1:{port}/v1",
                    "api": "openai-completions",
                    "apiKey": "test-key",
                    "models": [{"id": "fake-model", "name": "Fake", "contextWindow": 8192,
                                "maxTokens": 1024}],
                }
            }
        }, out)

    proc = subprocess.Popen(
        [pith, "--mode", "rpc", "--agent-dir", agent_dir,
         "--provider", "fake", "--model", "fake-model", "--no-plugins"],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
    )
    lines = queue.Queue()

    def read_stdout():
        for line in proc.stdout:
            lines.put(line.decode("utf-8", "replace"))

    threading.Thread(target=read_stdout, daemon=True).start()

    def send(payload):
        proc.stdin.write((json.dumps(payload) + "\n").encode("utf-8"))
        proc.stdin.flush()

    def wait_for(predicate, timeout):
        deadline = time.time() + timeout
        seen = []
        while time.time() < deadline:
            try:
                line = lines.get(timeout=max(0.05, deadline - time.time()))
            except queue.Empty:
                break
            try:
                event = json.loads(line)
            except json.JSONDecodeError:
                continue
            seen.append(event)
            if predicate(event):
                return event, seen
        return None, seen

    try:
        send({"id": "1", "type": "prompt", "message": "请只回复 RPC-OK"})
        settled, events = wait_for(
            lambda event: event.get("type") in ("agent_settled", "turn_end"), args.timeout)
        if settled is None:
            print("FAIL: 没有等到 agent_settled/turn_end")
            for event in events[-5:]:
                print(event)
            return 1

        send({"id": "2", "type": "get_last_assistant_text"})
        response, _ = wait_for(
            lambda event: event.get("type") == "response" and event.get("id") == "2",
            args.timeout)
        if response is None or not response.get("success"):
            print("FAIL: get_last_assistant_text 失败", response)
            return 1
        text = response.get("data", {}).get("text", "")
        if "RPC-OK" not in text:
            print("FAIL: 助手文本不符合预期:", repr(text))
            return 1

        send({"id": "3", "type": "bash", "command": "echo RPC-BASH"})
        bash_response, _ = wait_for(
            lambda event: event.get("type") == "response" and event.get("id") == "3",
            args.timeout)
        if bash_response is None or not bash_response.get("success"):
            print("FAIL: RPC bash 失败", bash_response)
            return 1
        bash_text = bash_response.get("data", {}).get("output", "")
        if "RPC-BASH" not in bash_text:
            print("FAIL: RPC bash 输出不符合预期:", repr(bash_text))
            return 1

        proc.stdin.close()
        try:
            code = proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()
            print("FAIL: stdin EOF 后进程未退出")
            return 1
        if code != 0:
            print("FAIL: 进程退出码", code)
            print(proc.stderr.read().decode("utf-8", "replace")[-2000:])
            return 1
        print("OK: RPC 冒烟通过（SSE + JSONL + assistant + bash）")
        return 0
    finally:
        server.shutdown()
        try:
            proc.kill()
        except Exception:
            pass


if __name__ == "__main__":
    sys.exit(main())
