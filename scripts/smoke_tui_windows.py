#!/usr/bin/env python3
"""Windows TUI 冒烟：用 pywinpty 创建 ConPTY，驱动 pith 进入 TUI 再退出。

依赖（仅开发/夜间 CI 需要）：
    python -m pip install --user pywinpty

用法：
    python scripts/smoke_tui_windows.py [--pith build-win/RelWithDebInfo/pith.exe]

覆盖：默认 TUI 进入、首屏状态栏、键入、bracketed paste、SGR 鼠标事件、
窗口缩放重绘、Ctrl-C 清空、Ctrl-D 退出。
"""

import argparse
import os
import queue
import sys
import tempfile
import threading
import time

try:
    from winpty import PtyProcess
except ImportError:
    print("SKIP: 未安装 pywinpty（python -m pip install --user pywinpty）")
    sys.exit(0)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--pith", default=None)
    parser.add_argument("--timeout", type=float, default=15.0)
    parser.add_argument("--tui-mode", default="fullscreen", choices=["fullscreen", "regular"])
    parser.add_argument("--shell-only", action="store_true", help="只验证 !shell 命令后结束进程")
    args = parser.parse_args()

    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    pith = args.pith or os.path.join(root, "build-win", "RelWithDebInfo", "pith.exe")
    if not os.path.isfile(pith):
        print(f"SKIP: 找不到 {pith}")
        return 0

    agent_dir = tempfile.mkdtemp(prefix="pith-tui-中文 空格-")
    proc = PtyProcess.spawn(
        [pith, "--no-plugins", "--agent-dir", agent_dir, "--tui-mode", args.tui_mode],
        dimensions=(40, 120),
    )
    chunks = queue.Queue()
    stop = threading.Event()

    def reader():
        while not stop.is_set():
            try:
                data = proc.read(4096)
            except Exception:
                break
            if not data:
                break
            chunks.put(data)

    threading.Thread(target=reader, daemon=True).start()
    output = ""

    def collect(predicate, timeout):
        nonlocal output
        deadline = time.time() + timeout
        while time.time() < deadline:
            try:
                output += chunks.get(timeout=max(0.05, deadline - time.time()))
            except queue.Empty:
                break
            if predicate(output):
                return True
        return predicate(output)

    def drain():
        nonlocal output
        while True:
            try:
                output += chunks.get_nowait()
            except queue.Empty:
                return

    try:
        def first_frame(text):
            if "deepseek" not in text:
                return False
            return args.tui_mode != "fullscreen" or "\x1b[?1049h" in text

        if not collect(first_frame, args.timeout):
            print("FAIL: TUI 未在超时内完成首屏渲染")
            print(repr(output[-2000:]))
            return 1

        if args.shell_only:
            proc.write("!echo TUI-SHELL" + chr(13))
            if not collect(lambda text: "TUI-SHELL" in text, 10):
                print("FAIL: !shell 命令未产生输出")
                return 1
            print("OK: Windows TUI ConPTY !shell 冒烟通过")
            return 0

        proc.write("hello world")
        if not collect(lambda text: "hello world" in text, 5):
            print("FAIL: 键入内容未回显")
            return 1

        proc.write("\x1b[200~pasted-line\x1b[201~")
        if not collect(lambda text: "pasted-line" in text, 5):
            print("FAIL: bracketed paste 未生效")
            return 1

        if args.tui_mode == "fullscreen":
            before = len(output)
            proc.write("[<0;10;5M[<0;10;5m[<64;10;5M")
            collect(lambda _text: False, 0.5)
            drain()
            if len(output) <= before:
                print("FAIL: SGR 鼠标事件没有产生任何反馈")
                return 1
            if not proc.isalive():
                print("FAIL: 鼠标事件后进程退出")
                return 1

            before = len(output)
            proc.setwinsize(30, 80)
            collect(lambda _text: False, 1.0)
            drain()
            if len(output) <= before:
                print("FAIL: 窗口缩放后没有重绘输出")
                return 1

        proc.write("\x03")  # Ctrl-C 清空输入
        time.sleep(0.3)
        proc.write("\x04")  # Ctrl-D 退出
        deadline = time.time() + 5
        while time.time() < deadline and proc.isalive():
            time.sleep(0.1)
        drain()
        if proc.isalive():
            print("FAIL: Ctrl-D 后进程未退出")
            return 1
        print(f"OK: Windows TUI ConPTY 冒烟通过（{args.tui_mode}：首屏/键入/粘贴/退出）")
        return 0
    finally:
        stop.set()
        try:
            proc.terminate()
        except Exception:
            pass


if __name__ == "__main__":
    sys.exit(main())
