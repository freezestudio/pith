# pith Python RPC SDK

`pith_rpc.py` 是一个零依赖的 JSONL RPC 客户端，用 Python 启动并控制
`pith --mode rpc`。适合脚本、CI、编辑器集成和跨语言宿主。

## 使用

```python
from pith_rpc import PithRPC, RpcEvent

def on_event(event: RpcEvent) -> None:
    if event.type == "message_update":
        delta = event.payload.get("assistantMessageEvent", {}).get("delta")
        if delta:
            print(delta, end="", flush=True)

with PithRPC(["--no-session", "--model", "deepseek/deepseek-flash"],
             on_event=on_event) as client:
    client.prompt("列出当前目录的文件")
    print(client.get_last_assistant_text())
    print(client.get_state())
```

- `executable=` 指定 pith 路径；未指定时依次查找 `PATH` 和源码树的
  `build/pith`。
- `command=` 可直接给完整命令（测试或包装用）。
- `on_permission=` 处理 `permission_request`，返回 `True`/`False`；
  未提供时默认拒绝。
- 所有方法都有超时；`close()` 会关闭 stdin 并等待进程退出。

## 测试

```bash
python3 sdk/python/test_pith_rpc.py
python3 sdk/python/example.py "介绍这个仓库"
```

`fake_pith.py` 是测试用的最小 RPC 对端，不依赖网络或模型。
