#!/usr/bin/env python3
"""CLI 冒烟：用本地假 OpenAI SSE server 跑 print / json 两种模式。

用法：
    python scripts/smoke_cli.py [--pith build-win/RelWithDebInfo/pith.exe]

覆盖：真实 pith 进程、models.json、HTTP/SSE、print 输出、JSON 事件流。
"""

import argparse
import http.server
import json
import os
import subprocess
import sys
import tempfile
import threading


class Handler(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        self.rfile.read(length)
        chunks = [
            {"id": "1", "object": "chat.completion.chunk", "model": "fake-model",
             "choices": [{"index": 0, "delta": {"role": "assistant", "content": ""},
                          "finish_reason": None}]},
            {"id": "1", "object": "chat.completion.chunk", "model": "fake-model",
             "choices": [{"index": 0, "delta": {"content": "CLI-OK"},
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


def find_pith(root, explicit):
    if explicit:
        return explicit
    for candidate in (
        os.path.join(root, "build-win", "RelWithDebInfo", "pith.exe"),
        os.path.join(root, "build", "pith"),
        os.path.join(root, "build", "pith.exe"),
    ):
        if os.path.isfile(candidate):
            return candidate
    return None


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--pith", default=None)
    parser.add_argument("--timeout", type=float, default=30.0)
    args = parser.parse_args()

    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    pith = find_pith(root, args.pith)
    if not pith or not os.path.isfile(pith):
        print("SKIP: 找不到 pith 可执行文件")
        return 0

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    port = server.server_address[1]
    threading.Thread(target=server.serve_forever, daemon=True).start()

    agent_dir = tempfile.mkdtemp(prefix="pith-cli-中文 空格-")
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

    base = [pith, "--agent-dir", agent_dir, "--provider", "fake", "--model", "fake-model",
            "--no-plugins", "--no-thinking"]
    try:
        # print 模式
        print_result = subprocess.run(
            base + ["-p", "请只回复 CLI-OK"],
            capture_output=True, text=True, timeout=args.timeout)
        if print_result.returncode != 0 or "CLI-OK" not in print_result.stdout:
            print("FAIL: print 模式")
            print("stdout:", print_result.stdout[-1000:])
            print("stderr:", print_result.stderr[-1000:])
            return 1

        # json 模式
        json_result = subprocess.run(
            base + ["--mode", "json", "-p", "请只回复 CLI-OK"],
            capture_output=True, text=True, timeout=args.timeout)
        if json_result.returncode != 0 or "CLI-OK" not in json_result.stdout:
            print("FAIL: json 模式")
            print("stdout:", json_result.stdout[-1000:])
            print("stderr:", json_result.stderr[-1000:])
            return 1
        for line in json_result.stdout.splitlines():
            if line.strip():
                json.loads(line)
        doctor = subprocess.run(
            [pith, "--agent-dir", agent_dir, "doctor", "--json"],
            capture_output=True, text=True, timeout=args.timeout)
        if doctor.returncode != 0:
            print("FAIL: doctor --json 退出码", doctor.returncode)
            print(doctor.stderr[-1000:])
            return 1
        report = json.loads(doctor.stdout)
        sections = {item.get("name") for item in report.get("sections", [])}
        if not {"sandbox", "shell"} <= sections:
            print("FAIL: doctor --json 缺少 sandbox/shell 段:", sections)
            return 1
        sandbox = subprocess.run(
            [pith, "sandbox", "status"], capture_output=True, text=True, timeout=args.timeout)
        if sandbox.returncode != 0 or "backend:" not in sandbox.stdout:
            print("FAIL: sandbox status")
            print(sandbox.stdout[-500:], sandbox.stderr[-500:])
            return 1
        if "backend: appcontainer" in sandbox.stdout:
            work = tempfile.mkdtemp(prefix="pith-sandbox-exec-")
            inside = os.path.join(work, "inside.txt")
            outside = os.path.join(os.path.dirname(work), "pith-sandbox-outside.txt")
            try:
                os.remove(outside)
            except OSError:
                pass
            run_inside = subprocess.run(
                [pith, "sandbox", "exec", "echo SANDBOX-EXEC>inside.txt"],
                cwd=work, capture_output=True, text=True, timeout=args.timeout)
            if run_inside.returncode != 0 or not os.path.exists(inside):
                print("FAIL: sandbox exec 工作区写入")
                print(run_inside.stdout[-500:], run_inside.stderr[-500:])
                return 1
            run_outside = subprocess.run(
                [pith, "sandbox", "exec", r"echo NO>..\pith-sandbox-outside.txt"],
                cwd=work, capture_output=True, text=True, timeout=args.timeout)
            if os.path.exists(outside):
                print("FAIL: sandbox exec 工作区外写入未被拒绝")
                return 1
            if run_outside.returncode == 0:
                print("FAIL: sandbox exec 外部写入应返回非零")
                return 1
            print("OK: sandbox exec 工作区/外部写入符合预期")
            import shutil
            shutil.rmtree(work, ignore_errors=True)
        print("OK: CLI 冒烟通过（print + json + doctor --json + sandbox status）")
        return 0
    finally:
        server.shutdown()


if __name__ == "__main__":
    sys.exit(main())
