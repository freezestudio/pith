"""Run one prompt through a real pith RPC process.

    python3 sdk/python/example.py "列出当前目录的文件"

Set PITH_BIN if pith is not on PATH.
"""

from __future__ import annotations

import os
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from pith_rpc import PithRPC  # noqa: E402


def main() -> int:
    prompt = sys.argv[1] if len(sys.argv) > 1 else "用一句话介绍这个仓库"
    seen = []

    def on_event(event):
        seen.append(event.type)
        if event.type == "message_update":
            delta = (event.payload.get("assistantMessageEvent") or {}).get("delta")
            if delta:
                print(delta, end="", flush=True)

    with PithRPC(["--no-session"], executable=os.environ.get("PITH_BIN"), on_event=on_event) as client:
        client.prompt(prompt)
        print()
        print("last:", client.get_last_assistant_text())
        print("events:", len(seen))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
