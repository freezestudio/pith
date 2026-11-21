"""Standalone SDK smoke test: python3 sdk/python/test_pith_rpc.py"""

from __future__ import annotations

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from pith_rpc import PithRPC, RpcEvent  # noqa: E402


def main() -> int:
    fake = str(Path(__file__).resolve().parent / "fake_pith.py")
    seen: list[RpcEvent] = []
    with PithRPC(command=[sys.executable, fake], on_event=seen.append) as client:
        result = client.prompt("hello")
        assert result == {"text": "ok"}, result
        state = client.get_state()
        assert state["model"]["id"] == "fake", state
        assert client.get_last_assistant_text() == "ok"
        assert any(event.type == "message_update" for event in seen), seen
    print("sdk: ok")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
