"""Minimal Python client for pith's JSONL RPC mode.

Usage:
    from pith_rpc import PithRPC

    with PithRPC(["--no-session", "--model", "deepseek/deepseek-flash"]) as client:
        client.prompt("List the files in this directory")
        print(client.last_assistant_text())

The client spawns `pith --mode rpc` and speaks one JSON object per line over
stdin/stdout. Events (records without a matching request id) are delivered to
``on_event``. Permission requests are answered through ``on_permission``;
without a handler they are denied.
"""

from __future__ import annotations

import json
import queue
import shutil
import subprocess
import threading
import time
from concurrent.futures import Future
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Callable, Iterable, Optional


class PithError(RuntimeError):
    """Raised for protocol failures or failed RPC commands."""

    def __init__(self, message: str, *, command: str = "", data: Any = None) -> None:
        super().__init__(message)
        self.command = command
        self.data = data


@dataclass
class RpcEvent:
    type: str
    payload: dict[str, Any]


class PithRPC:
    """A long-lived pith JSONL RPC process."""

    def __init__(
        self,
        args: Optional[Iterable[str]] = None,
        *,
        command: Optional[list[str]] = None,
        executable: Optional[str] = None,
        cwd: Optional[str | Path] = None,
        env: Optional[dict[str, str]] = None,
        on_event: Optional[Callable[[RpcEvent], None]] = None,
        on_permission: Optional[Callable[[dict[str, Any]], bool]] = None,
        startup_timeout: float = 10.0,
    ) -> None:
        self._args = list(args or [])
        self._on_event = on_event
        self._on_permission = on_permission
        self._pending: dict[str, Future] = {}
        self._lock = threading.Lock()
        self._next_id = 0
        self._closed = False
        self._stderr_lines: queue.Queue[str] = queue.Queue()

        if command is not None:
            argv = [*command, *self._args]
        else:
            binary = executable or shutil.which("pith")
            if binary is None:
                # Allow running from a source checkout without installing pith.
                candidate = Path(__file__).resolve().parents[2] / "build" / "pith"
                if candidate.is_file():
                    binary = str(candidate)
            if binary is None:
                raise PithError("找不到 pith 可执行文件；请安装 pith 或用 executable= 指定")
            argv = [binary, "--mode", "rpc", *self._args]
        self._process = subprocess.Popen(
            argv,
            cwd=str(cwd) if cwd is not None else None,
            env=env,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            bufsize=1,
        )
        self._stdout_thread = threading.Thread(target=self._read_stdout, daemon=True)
        self._stderr_thread = threading.Thread(target=self._read_stderr, daemon=True)
        self._stdout_thread.start()
        self._stderr_thread.start()

        # Wait for the process to accept input; failures usually surface here.
        time.sleep(0)
        if self._process.poll() is not None:
            raise PithError(f"pith 退出（code={self._process.returncode}）：{self.stderr_text()}")

    # ---------------------------------------------------------------- lifecycle
    def __enter__(self) -> "PithRPC":
        return self

    def __exit__(self, *exc: object) -> None:
        self.close()

    def close(self, timeout: float = 5.0) -> None:
        if self._closed:
            return
        self._closed = True
        try:
            if self._process.stdin is not None:
                self._process.stdin.close()
        except OSError:
            pass
        try:
            self._process.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            self._process.terminate()
            try:
                self._process.wait(timeout=2)
            except subprocess.TimeoutExpired:
                self._process.kill()
        with self._lock:
            for future in self._pending.values():
                if not future.done():
                    future.set_exception(PithError("pith 进程已关闭"))
            self._pending.clear()

    @property
    def returncode(self) -> Optional[int]:
        return self._process.returncode

    def stderr_text(self) -> str:
        lines = []
        while True:
            try:
                lines.append(self._stderr_lines.get_nowait())
            except queue.Empty:
                break
        return "".join(lines)

    # ------------------------------------------------------------------- reads
    def _read_stdout(self) -> None:
        assert self._process.stdout is not None
        for line in self._process.stdout:
            line = line.strip()
            if not line:
                continue
            try:
                record = json.loads(line)
            except json.JSONDecodeError:
                continue
            if not isinstance(record, dict):
                continue
            record_type = record.get("type", "")
            request_id = record.get("id")
            if record_type == "response" and isinstance(request_id, str):
                self._resolve(request_id, record)
                continue
            if record_type == "permission_request":
                self._handle_permission(record)
                continue
            if self._on_event is not None:
                try:
                    self._on_event(RpcEvent(record_type, record))
                except Exception:
                    # A broken observer must not kill the reader thread.
                    pass
        self._fail_pending(PithError("pith 进程已退出"))

    def _read_stderr(self) -> None:
        assert self._process.stderr is not None
        for line in self._process.stderr:
            self._stderr_lines.put(line)

    def _resolve(self, request_id: str, record: dict[str, Any]) -> None:
        with self._lock:
            future = self._pending.pop(request_id, None)
        if future is None or future.done():
            return
        if record.get("success", False):
            future.set_result(record.get("data"))
        else:
            future.set_exception(
                PithError(
                    record.get("error", "RPC command failed"),
                    command=record.get("command", ""),
                    data=record.get("data"),
                )
            )

    def _fail_pending(self, error: Exception) -> None:
        with self._lock:
            pending = list(self._pending.values())
            self._pending.clear()
        for future in pending:
            if not future.done():
                future.set_exception(error)

    def _handle_permission(self, record: dict[str, Any]) -> None:
        allow = False
        if self._on_permission is not None:
            try:
                allow = bool(self._on_permission(record))
            except Exception:
                allow = False
        self._send(
            {
                "type": "permission_response",
                "requestId": record.get("id", ""),
                "allow": allow,
            }
        )

    # ------------------------------------------------------------------ writes
    def _send(self, message: dict[str, Any]) -> None:
        if self._closed or self._process.stdin is None:
            raise PithError("pith 进程已关闭")
        self._process.stdin.write(json.dumps(message, ensure_ascii=False) + "\n")
        self._process.stdin.flush()

    def request(self, command: str, timeout: float = 600.0, **params: Any) -> Any:
        """Send one command and wait for its response."""
        with self._lock:
            self._next_id += 1
            request_id = f"py-{self._next_id}"
            future: Future = Future()
            self._pending[request_id] = future
        payload = {"type": command, "id": request_id, **params}
        try:
            self._send(payload)
        except Exception:
            with self._lock:
                self._pending.pop(request_id, None)
            raise
        return future.result(timeout=timeout)

    # --------------------------------------------------------------- high level
    def prompt(self, message: str, timeout: float = 600.0, **params: Any) -> Any:
        return self.request("prompt", timeout=timeout, message=message, **params)

    def steer(self, message: str) -> Any:
        return self.request("steer", message=message)

    def follow_up(self, message: str) -> Any:
        return self.request("follow_up", message=message)

    def abort(self, timeout: float = 30.0) -> Any:
        return self.request("abort", timeout=timeout)

    def get_state(self) -> dict[str, Any]:
        return self.request("get_state")

    def get_messages(self) -> list[dict[str, Any]]:
        return self.request("get_messages").get("messages", [])

    def get_last_assistant_text(self) -> Optional[str]:
        return self.request("get_last_assistant_text")

    def set_model(self, provider: str, model_id: str) -> dict[str, Any]:
        return self.request("set_model", provider=provider, modelId=model_id)

    def set_thinking_level(self, level: str) -> dict[str, Any]:
        return self.request("set_thinking_level", level=level)

    def bash(self, command: str, timeout: float = 120.0) -> dict[str, Any]:
        return self.request("bash", timeout=timeout, command=command)

    def last_assistant_text(self) -> Optional[str]:
        return self.get_last_assistant_text()
