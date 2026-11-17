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
        └─ 有工具调用 → 按 execution_mode 执行整批 → 追加 toolResult → 下一轮
```

每轮结束都会检查队列，因此 steering 可以在任意时刻进入下一次请求。

## 二、三种中断

| 机制 | 触发时机 | 行为 |
|---|---|---|
| **steering** | agent 工作中 | 串行批：中断**剩余**工具（未执行的补 `isError` toolResult），已执行的保留；并发批：已派发的工具会跑完，steering 在批结束后进入下一轮；消息追加在 assistant 之后 |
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

并发批已经派发的工具无法收回；它们通过 `ToolContext::abort` 自行尽快退出。串行批在
每个工具前检查 abort/steering，因此能跳过尚未开始的调用。

## 三、事件流

`AgentEvent::Kind`：

```
AgentStart
  TurnStart
    MessageStart           (assistant 占位)
    MessageDelta × N       channel = text / thinking / tool
    MessageEnd             (完整 assistant 消息)
    ToolStart              (id/name/arguments；并发批先派发整批)
    ToolUpdate             (bash 等流式工具的增量文本；仅串行批)
    ToolEnd                (完整 toolResult 消息；仍按 toolCall 顺序)
  TurnStart ...
  MessageEnd               (steering / follow-up 的 user 消息)
AgentEnd                   reason = completed / aborted / error
```

事件同步回调，运行在调用 `run()` 的线程（并发工具本身在 worker 线程，但事件与
session 写入都回到调用线程）。TUI/print 模式只需消费这个事件流。

## 四、工具接口

```cpp
class Tool {
public:
  virtual std::string_view name() const noexcept = 0;
  virtual std::string_view description() const noexcept = 0;
  virtual Json parameters() const = 0;              // JSON Schema
  virtual ToolExecutionMode execution_mode() const noexcept {
    return ToolExecutionMode::Sequential;   // 默认串行
  }
  virtual ToolResult execute(const Json& arguments,
                             const ToolContext& context) = 0;
};
```

- 参数永远来自模型，按不可信输入校验；非法 JSON 在 agent 层拦下，不调用工具。
- 权限策略在 before hook 之前执行：`allow` 继续、`deny` 直接生成错误结果、`ask`
  通过 `confirm_tool` 交互确认；没有确认回调时按拒绝处理。
- `execution_mode()` 决定一批 tool call 能否并发：只有整批工具都返回 `Parallel` 才
  并发；任一工具返回 `Sequential`、或整批只有 1 个调用时，走串行路径。内置
  `read/grep/find/ls` 声明并行，`write/edit/bash` 与扩展/MCP 工具默认串行。
- 并发批分三段：顺序准备（解析参数 + `before_tool`）→ 并发执行 → 按原始顺序
  `after_tool` 并写 session。因此 toolResult 顺序始终与 assistant 的 toolCall 顺序一致。
- 声明 `Parallel` 的工具必须线程安全，且不能依赖与其他工具的执行顺序。
- 工具异常转成 `isError` 的 toolResult，模型可据此重试。
- 未知工具同样返回错误结果，而不是终止 run。
- `ToolContext` 提供 `cwd`、abort、sandbox、`registry`、`execute_tool` 回调与
  `on_tools_changed`（deferred 工具激活后写会话）。
- **嵌套工具调用**：工具可调用 `context.execute_tool(name, args, on_update)` 再执行
  其他工具（codemode 的基础）。嵌套调用走同一套权限、before/after hook 与 sandbox；
  限制为 256 次 / 深度 8 / 单次参数 8 KiB / 参数总量 32 KiB，超限会把
  `nestedCalls.complete` 置为 false。记录写入父 toolResult 的 `nestedCalls`
  （`id`/`name`/`status`/`arguments`/`durationMs`/`error`），不产生独立 toolResult。
  嵌套调用只在当前工具执行线程内有效；会调用 `execute_tool` 的工具应声明
  `Sequential`。

## 五、会话一致性

- assistant 的每个 `toolCall` 都会得到一条 `toolResult`，包括因 steering/abort 未执行的（标记 `isError`）。这样 pi 再次加载会话时不会出现悬空工具调用。
- provider 报错时 run 结束，会话最后一条是 user 消息，可用 `continue_run()` 重试。
- `max_turns`（默认 0 = 不限，正数才设上限）防止工具死循环；触发时 `RunResult.error` 说明原因。

## 六、测试

```bash
ctest --test-dir build --output-on-failure

# 真实端到端（两个端点各跑一轮工具闭环）
PITH_LIVE_TESTS=1 DEEPSEEK_API_KEY=... ./build/tests/test_agent
```

离线用例覆盖：单轮、工具闭环、未知工具、坏参数、steering 中断、follow-up、abort（请求中/工具中）、max_turns、默认不限轮数（超过旧 50 轮仍完成）、嵌套调用记录与深度限制、持久化重载，以及并行批的真实并发/结果顺序、`sequential` 开关、含串行工具的混合批、并发批中的 before hook 拒绝。

2026-11-13 实测：

```
live agent openai（1391 ms，2 轮）：北京现在天气晴，气温 25°C...
live agent anthropic（2 轮）：上海目前天气**晴**，气温 **25°C**...
```

## 七、限制

- `run()` 是同步阻塞的，由 `pi::async::Runtime::on_pool` 负责并发。
- 工具执行目前无沙箱（landlock/seccomp 后续接入）。
- 并发批使用 `std::async` 直接派发；同一批的工具数量即线程数量，模型返回超大工具批
  时没有并发上限。
- 并发批无法中途取消已派发的工具；abort/steering 的粒度是“批边界 + 工具自身轮询”。
- 嵌套工具调用不单独发 `tool_execution_*` 事件（只写 `nestedCalls`），TUI/RPC 暂不
  实时显示嵌套步骤；嵌套调用也不能跨线程（工具自己 spawn 的线程里不可用）。
