# rpc：JSONL stdio 双向协议

> 长驻进程模式：stdin 收命令，stdout 发响应与事件。协议对齐 pi 的 RPC 子集，
> 供编辑器、IDE、脚本等非 Node 宿主控制 agent。

## 一、启动

```bash
pith --mode rpc --no-thinking
pith --mode rpc --session /tmp/demo.jsonl --cwd ./repo
```

- 其余选项（`--api`、`--model`、`--base-url`、`--api-key`、`--session`、`-c`、
  `--session-dir`、`--max-turns` 等）与 print 模式相同。
- 不需要位置参数 prompt；prompt 通过命令发送。
- stdout 只写协议记录，诊断信息走 stderr。

## 二、帧格式

每行一个完整 JSON 对象，以 LF 结束（读取时接受 CRLF）。规则：

- 空行忽略。
- 非法 JSON 返回 `command: "parse"` 的失败响应，不中断进程。
- 命令可带字符串 `id`，响应原样回传；命令异步执行，客户端按 `id` 关联。

响应：

```json
{"id":"req-1","type":"response","command":"get_state","success":true,"data":{}}
{"id":"req-3","type":"response","command":"fork","success":false,"error":"Unsupported command: fork"}
```

## 三、支持的命令

| 命令 | 说明 |
|---|---|
| `prompt` | `message` 必填；展开模板/skill/MCP prompt 后启动一轮，运行中需带 `streamingBehavior` |
| `steer` | `message` 必填，展开模板/skill/MCP prompt 后加入 steering 队列 |
| `follow_up` | `message` 必填，加入 follow-up 队列 |
| `abort` | 中止当前任务，等待空闲后返回 |
| `clear_queue` | 清空两个队列并返回文本 |
| `get_state` | 模型元数据（含显示名）、thinking、isStreaming、isCompacting、steeringMode/followUpMode、会话路径/ID/名称、消息数、待处理数、contextTokens/contextWindow、自动压缩开关、`sandbox`/`sandboxBackend`、`diagnostics`（models.json 加载诊断数组，pith 扩展） |
| `get_messages` | 当前会话的 user/assistant/toolResult message（不含 system prompt，与 pi 一致） |
| `get_entries` | 按 append 顺序返回 entry；支持 `since` 游标与 `leafId` |
| `get_tree` | entry 树（entry/children）与 leafId |
| `get_last_assistant_text` | 最后一条有文本的 assistant 消息，无则 `null` |
| `get_session_stats` | 消息计数、tool 调用数、token 与 cost（含 compaction/branch_summary）、contextUsage 百分比 |
| `compact` | `customInstructions` 可选，同步压缩上下文 |
| `set_auto_compaction` | `{"enabled": true\|false}` 开关自动压缩 |
| `set_model` | `provider` + `modelId`，热切换模型并返回模型对象 |
| `set_session_name` | `name` 必填，写入 `session_info`；空名称拒绝 |
| `bash` | `command` 必填；异步执行，返回 output/exitCode/cancelled/truncated |
| `abort_bash` | 中止正在运行的 `bash` |
| `export_html` | `outputPath` 可选；导出当前会话为 HTML，返回 `{path}` |
| `new_session` | 新建空会话并切换，返回 `{cancelled}` |
| `clone` | 复制当前会话并切换 |
| `fork` | `entryId` 可选；从指定 entry 分叉或复制当前会话 |
| `switch_session` | `sessionPath` 必填；切换到当前 cwd 的已有会话 |
| `get_fork_messages` | 返回当前分支中的 user 消息 `{entryId,text}` |
| `get_available_models` | 返回注册表中的全部模型 |
| `cycle_model` | 在 `--models` 循环集合中切到下一个模型；返回模型对象或 `null` |
| `set_thinking_level` | `level` 必填；按模型能力 clamp，返回 `{level}` |
| `cycle_thinking_level` | 循环 thinking 级别；不支持 thinking 时返回 `null` |
| `get_available_thinking_levels` | 返回 `{levels}`（非 reasoning 模型只有 `off`） |
| `set_auto_retry` | `enabled` 布尔；provider 重试耗尽后是否自动重试 |
| `abort_retry` | 取消当前自动重试等待（不中止整个任务） |
| `set_steering_mode` | `mode` 为 `all` 或 `one-at-a-time` |
| `set_follow_up_mode` | `mode` 为 `all` 或 `one-at-a-time` |
| `get_commands` | 返回 prompt templates、skills 与 MCP prompts 的 `{name,description,source,sourceInfo}` |
| `get_plugins` | 返回 `{plugins,hooks,droppedEvents,trustKeys}`：插件清单/签名、最近钩子、流事件丢弃计数 |
| `permission_response` | `requestId` + `allow`，回应 `permission_request` |
| `extension_ui_response` | `requestId` + `value`/`cancelled`，回应 `extension_ui_request` |

插件钩子实时通知（无 `id`）：

```json
{"type":"plugin_hook","payload":{"hook":"tool_call","plugin":"demo","action":"rewrite","fields":["arguments"],"detail":"echo","durationUs":4200}}
```

`prompt` 的响应：

```json
{"id":"req-1","type":"response","command":"prompt","success":true,"data":{"disposition":"started"}}
```

- `started`：已启动一轮。
- `queued`：agent 正在运行时按 `streamingBehavior: "steer" | "followUp"` 入队。
- 运行中未指定 `streamingBehavior`：返回 `success:false`。

`abort` 会阻塞到当前 agent 完全停下（含工具执行与收尾），因此响应到达即表示已空闲。

## 四、事件流

运行期间按行输出与 `--mode json` 相同的事件，另加 `agent_settled`。
自动重试会额外输出 `auto_retry_start` / `auto_retry_end`（attempt、delayMs、errorMessage/aborted）：

```json
{"type":"agent_start"}
{"type":"message_end","message":{"role":"user",...}}
{"type":"turn_start","turn":0}
{"type":"message_start","message":{"role":"assistant","content":[]}}
{"type":"message_update","delta":{"type":"text_delta","text":"OK"}}
{"type":"message_end","message":{"role":"assistant",...}}
{"type":"tool_execution_start","toolCallId":"...","toolName":"bash","args":{...}}
{"type":"tool_execution_update","toolCallId":"...","toolName":"bash","text":"...","partialResult":{...}}
{"type":"tool_execution_end","toolCallId":"...","toolName":"bash","result":{...},"isError":false}
{"type":"permission_request","id":"perm-1","tool":"bash","args":{...},"reason":"..."}
{"type":"agent_end","reason":"completed"}
{"type":"agent_settled","aborted":false}
```

- `agent_end.reason`：`completed` / `aborted` / `error`。
- `compaction_start` / `compaction_end` 表示自动或手动压缩；失败时带 `errorMessage`。
- `agent_settled` 在 agent 不再自动继续（重试/compaction/队列均为空）后发出；
  `aborted=true` 表示本轮被中止。
- 会话中断/恢复以 JSONL 为准，`get_messages` 可随时拉取已落盘消息。

### 插件 UI

```json
{"type":"extension_ui_request","id":"ui-1","kind":"confirm","title":"...","text":"..."}
{"type":"extension_ui_request","id":"ui-2","kind":"select","items":["a","b"]}
{"type":"extension_ui_request","id":"ui-3","kind":"input","title":"..."}
```

客户端回复：

```json
{"id":"r1","type":"extension_ui_response","requestId":"ui-1","value":true}
{"id":"r2","type":"extension_ui_response","requestId":"ui-2","cancelled":true}
```

## 五、并发与生命周期

- 主线程读 stdin；agent 在独立工作线程运行，事件与响应通过同一把写锁按行输出。
- `abort()` / `steer()` / `follow_up()` 线程安全。
- 会话追加与 `get_messages` 读取通过 `Session` 的内部锁串行化。
- stdin EOF：中止在跑任务、join 工作线程后退出；SIGINT 同样触发中止。
- `abort` 后被中止轮次未消费的 steering / follow-up 会放回队列，下一轮开头注入
  （`get_state.pendingMessageCount` 可见）；需要丢弃时先发 `clear_queue`。
- 每轮 assistant 回复后优先消费 steering，即使本轮没有工具调用也会自动开下一轮；
  follow-up 仅在 steering 为空时消费。
- 新一轮开始前自动清除 abort 标志。
- 单进程同一时刻最多一轮 agent；新一轮必须在 `agent_settled` 之后发送。

## 六、客户端示例

```bash
printf '%s\n' '{"id":"1","type":"prompt","message":"只回复：OK"}' \
  | pith --mode rpc --no-thinking
```

Python（按行读取，避免把 U+2028 当分隔符）：

```python
import json, subprocess

p = subprocess.Popen(["pi", "--mode", "rpc"], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
p.stdin.write(json.dumps({"id": "1", "type": "prompt", "message": "Hello"}).encode() + b"\n")
p.stdin.flush()
for line in p.stdout:
    event = json.loads(line)
    if event.get("type") == "agent_settled":
        break
p.stdin.close()
```

## 七、测试

```bash
ctest --test-dir build --output-on-failure
./build/tests/test_rpc
```

离线用例使用阻塞式假 provider，覆盖：状态查询、消息快照、最后助手文本、steer 入队、
`clear_queue`、prompt 启动、运行中 steer、abort 等待空闲、事件序列、未实现命令与
非法 JSON。真实 DeepSeek 冒烟：

```bash
(prompt 命令; sleep 18) | ./build/pith --mode rpc --session /tmp/rpc.jsonl
```

2026-11-14 实测：

```
RESP prompt True {'disposition': 'started'}
EVENT agent_start
DELTA text_delta OK
EVENT agent_end completed
EVENT agent_settled aborted=False
```

## 八、限制

- 仅实现上表命令（36 个）；pi 的其余 RPC 命令返回 `Unsupported command`。
- 事件字段是本实现的稳定子集，尚未与 pi 的 RPC 事件逐字段对拍。
- 权限请求期间客户端必须回复 `permission_response`（或 `abort`）；阻塞中的 agent
  会等待任意长时间，abort 后按拒绝处理。`extension_ui_request` 在 abort 时同样取消。
- RPC `prompt` 暂不支持图片块注入（print/TUI 支持图片输入）。
