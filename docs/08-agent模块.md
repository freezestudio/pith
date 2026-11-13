# agent：多轮循环、steering / follow-up / abort

> 把 session、provider、工具串成可中断的多轮执行。所有消息仍由 session 落盘，agent 不直接碰文件。

## 一、循环语义

```
run(text)
  └─ 追加 user 消息
     └─ loop（最多 max_turns 轮）
        ├─ 消费排队中的 steering → 追加 user 消息
        ├─ 构建请求（当前活跃分支的全部 message + 工具 schema）
        ├─ provider.chat(流式) → 追加 assistant 消息
        ├─ 无工具调用？
        │    ├─ 有 follow-up → 追加后继续下一轮
        │    └─ 无 → 完成
        └─ 有工具调用 → 逐个执行 → 追加 toolResult → 下一轮
```

每轮结束都会检查队列，因此 steering 可以在任意时刻进入下一次请求。

## 二、三种中断

| 机制 | 触发时机 | 行为 |
|---|---|---|
| **steering** | agent 工作中 | 中断**剩余**工具（未执行的补 `isError` toolResult），已执行的保留；消息追加在 assistant 之后，下一轮可见 |
| **follow-up** | 仅在本轮无工具调用后 | 追加 user 消息，再开一轮 |
| **abort** | 任意时刻 | 中断 provider（libcurl 取消）或工具；已产生的 assistant 消息保留，`stopReason=aborted`；未消费的排队消息通过 `RunResult` 退回 |

`steer()` / `follow_up()` / `abort()` 都可在其他线程调用（内部加锁 / atomic）。

```cpp
auto result = loop.run("查一下天气", [](const AgentEvent& e) { /* 渲染 */ });

// 另一个线程
loop.steer("顺便看看明天");
loop.follow_up("最后总结一下");
loop.abort();
```

abort 后再次运行前需要 `clear_abort()`。

## 三、事件流

`AgentEvent::Kind`：

```
AgentStart
  TurnStart
    MessageStart           (assistant 占位)
    MessageDelta × N       channel = text / thinking / tool
    MessageEnd             (完整 assistant 消息)
    ToolStart              (id/name/arguments)
    ToolEnd                (完整 toolResult 消息)
  TurnStart ...
  MessageEnd               (steering / follow-up 的 user 消息)
AgentEnd                   reason = completed / aborted / error
```

事件同步回调，运行在调用 `run()` 的线程。TUI/print 模式只需消费这个事件流。

## 四、工具接口

```cpp
class Tool {
public:
  virtual std::string_view name() const noexcept = 0;
  virtual std::string_view description() const noexcept = 0;
  virtual Json parameters() const = 0;              // JSON Schema
  virtual ToolResult execute(const Json& arguments,
                             const ToolContext& context) = 0;
};
```

- 参数永远来自模型，按不可信输入校验；非法 JSON 在 agent 层拦下，不调用工具。
- 工具异常转成 `isError` 的 toolResult，模型可据此重试。
- 未知工具同样返回错误结果，而不是终止 run。
- `ToolContext` 提供 `cwd` 与 abort 标志，后续沙箱/权限也挂在这里。

## 五、会话一致性

- assistant 的每个 `toolCall` 都会得到一条 `toolResult`，包括因 steering/abort 未执行的（标记 `isError`）。这样 pi 再次加载会话时不会出现悬空工具调用。
- provider 报错时 run 结束，会话最后一条是 user 消息，可用 `continue_run()` 重试。
- `max_turns`（默认 50）防止工具死循环；触发时 `RunResult.error` 说明原因。

## 六、测试

```bash
ctest --test-dir build --output-on-failure

# 真实端到端（两个端点各跑一轮工具闭环）
PI_CPP_LIVE_TESTS=1 DEEPSEEK_API_KEY=... ./build/tests/test_agent
```

离线用例覆盖：单轮、工具闭环、未知工具、坏参数、steering 中断、follow-up、abort（请求中/工具中）、max_turns、持久化重载。

2026-11-13 实测：

```
live agent openai（1391 ms，2 轮）：北京现在天气晴，气温 25°C...
live agent anthropic（2 轮）：上海目前天气**晴**，气温 **25°C**...
```

## 七、限制

- `run()` 是同步阻塞的，由 `pi::async::Runtime::on_pool` 负责并发。
- 工具执行目前无沙箱（landlock/seccomp 后续接入）。
- 无重试/退避：provider 错误直接结束本轮 run。
- 不做上下文压缩；活跃分支全量发送，后续由 `context`/`compaction` 处理。
