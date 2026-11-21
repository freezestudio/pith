"""A tiny JSONL RPC peer used by test_pith_rpc.py."""

import json
import sys


def respond(request_id, command, data):
    print(json.dumps({"id": request_id, "type": "response", "command": command,
                      "success": True, "data": data}, ensure_ascii=False), flush=True)


for line in sys.stdin:
    line = line.strip()
    if not line:
        continue
    message = json.loads(line)
    kind = message.get("type")
    request_id = message.get("id")
    if kind == "prompt":
        print(json.dumps({"type": "message_update", "assistantMessageEvent": {"type": "text_delta",
                                                                             "delta": "ok"}},
                         ensure_ascii=False), flush=True)
        respond(request_id, "prompt", {"text": "ok"})
    elif kind == "get_state":
        respond(request_id, "get_state", {"model": {"id": "fake"}, "isStreaming": False})
    elif kind == "get_last_assistant_text":
        respond(request_id, "get_last_assistant_text", "ok")
    elif kind == "get_messages":
        respond(request_id, "get_messages", {"messages": []})
    elif kind == "permission_response":
        pass
    else:
        respond(request_id, kind, {})
