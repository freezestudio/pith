#!/usr/bin/env python3
"""确定性 OpenAI-compatible 流式 mock，用于 pi/pith JSON 对拍。

用法:
    python3 tests/golden/mock_openai.py [port]

- 普通请求返回 "你好，世界"；
- 模型工具列表包含 read 且用户 prompt 含“读文件”时，先返回一次 read 调用。
"""

import json
import sys
from http.server import BaseHTTPRequestHandler, HTTPServer

PORT = int(sys.argv[1]) if len(sys.argv) > 1 else 18082
TOOL_ARGUMENTS = '{"path":"golden.txt"}'


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def do_POST(self):
        length = int(self.headers.get("content-length", "0"))
        body = self.rfile.read(length)
        try:
            request = json.loads(body)
        except Exception:
            request = {}

        messages = request.get("messages", [])
        tool_names = [tool.get("function", {}).get("name") for tool in request.get("tools", [])]
        want_tool = (
            "read" in tool_names
            and any(
                message.get("role") == "user" and "读文件" in str(message.get("content", ""))
                for message in messages
            )
            and not any(message.get("role") == "tool" for message in messages)
        )

        self.send_response(200)
        self.send_header("content-type", "text/event-stream")
        self.send_header("cache-control", "no-cache")
        self.send_header("connection", "close")
        self.close_connection = True
        self.end_headers()

        def send(payload):
            self.wfile.write(b"data: " + json.dumps(payload, ensure_ascii=False).encode() + b"\n\n")
            self.wfile.flush()

        base = {
            "id": "chatcmpl-golden",
            "object": "chat.completion.chunk",
            "created": 0,
            "model": "golden-model",
        }
        if want_tool:
            send({**base, "choices": [{
                "index": 0,
                "delta": {
                    "role": "assistant",
                    "tool_calls": [{
                        "index": 0,
                        "id": "call_golden_1",
                        "type": "function",
                        "function": {"name": "read", "arguments": TOOL_ARGUMENTS},
                    }],
                },
                "finish_reason": None,
            }]})
            send({**base, "choices": [{"index": 0, "delta": {}, "finish_reason": "tool_calls"}]})
        else:
            for piece in ("你好", "，世界"):
                send({**base, "choices": [{
                    "index": 0,
                    "delta": {"role": "assistant", "content": piece},
                    "finish_reason": None,
                }]})
            send({
                **base,
                "choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}],
                "usage": {
                    "prompt_tokens": 11,
                    "completion_tokens": 4,
                    "total_tokens": 15,
                    "prompt_tokens_details": {"cached_tokens": 0},
                },
            })
        self.wfile.write(b"data: [DONE]\n\n")
        self.wfile.flush()


if __name__ == "__main__":
    HTTPServer(("127.0.0.1", PORT), Handler).serve_forever()
