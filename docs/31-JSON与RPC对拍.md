# JSON / RPC 字段对拍（pi 1.6.0）

> 基线：pi 1.6.0（本机安装），pith 0.1.11 + 本轮事件对齐。
> 目标：把 CLI `--mode json` 与 `--mode rpc` 的事件名、字段与 pi 对齐到
> “同一形状、可稳定回归”的程度，并用 golden 锁定。

## 一、对拍方法

两边都指向同一个确定性的 OpenAI-compatible mock，避免模型输出差异：

1. 起 mock（`tests/golden/mock_openai.py`）：普通请求返回 `你好，世界`；
   带 `read` 工具且 prompt 含“读文件”时返回一次 `read` 工具调用。
2. pi 使用临时 `PI_CODING_AGENT_DIR`，其中 `models.json` 的 `baseUrl`
   指向 mock；pith 使用 `--agent-dir` 与同样的 `models.json`。
3. 用相同 prompt 分别跑 `--mode json`，逐行比较事件。

```bash
python3 tests/golden/mock_openai.py 18082 &

# 普通文本
PI_CODING_AGENT_DIR=/tmp/pi-agent PI_OFFLINE=1 \
  pi --no-session --no-extensions --no-skills --no-prompt-templates \
     --no-context-files --provider golden --model golden-model \
     --mode json -p "hello" > /tmp/pi.jsonl

./build/pith --mode json --agent-dir /tmp/pith-agent \
  --no-session --no-mcp --no-extensions --no-plugins --no-skills \
  --no-prompt-templates --no-context-files --model golden/golden-model \
  -p "hello" > /tmp/pith.jsonl
```

两个临时 agent 目录都需要一份 `models.json`：

```json
{
  "providers": {
    "golden": {
      "name": "Golden",
      "baseUrl": "http://127.0.0.1:18082/v1",
      "apiKey": "test-key",
      "api": "openai-completions",
      "models": [{
        "id": "golden-model",
        "name": "Golden Model",
        "reasoning": false,
        "input": ["text"],
        "contextWindow": 100000,
        "maxTokens": 4096,
        "cost": {"input": 0, "output": 0, "cacheRead": 0, "cacheWrite": 0}
      }]
    }
  }
}
```

## 二、事件序列对照

同一段“纯文本”回复：

```text
pi    session agent_start turn_start
      message_start/system message_end/system
      message_start/user message_end/user
      message_start/assistant
      message_update/text_start text_delta text_delta text_end
      message_end/assistant turn_end agent_end agent_settled

pith  session agent_start
      message_start/system message_end/system
      message_start/user message_end/user
      turn_start
      message_start/assistant
      message_update/text_start text_delta text_delta text_end
      message_end/assistant turn_end agent_end agent_settled
```

一次工具调用（`read`）后继续文本：

```text
pi    ... message_update/toolcall_start toolcall_delta toolcall_end
      message_end/assistant tool_execution_start tool_execution_end
      message_start/toolResult message_end/toolResult turn_end
      turn_start ... message_update/text_* ... turn_end
      agent_end agent_settled

pith  ... 同序（turn_start 位置与纯文本相同：在 user 消息之后）
```

已对齐的字段：

- 顶层 `session` / `agent_start` / `turn_start` / `turn_end` / `agent_end` /
  `agent_settled`。
- `message_start` / `message_end` 覆盖 system、user、assistant、toolResult。
- `message_update.assistantMessageEvent`：`text_*` / `thinking_*` /
  `toolcall_start|delta|end`；`toolcall_end.toolCall` 带解析后的参数。
- `tool_execution_end.durationMs`。
- `agent_end.messages`（当前分支消息快照）与 `willRetry`。
- RPC `get_state`：`isCompacting`、`steeringMode`、`followUpMode`，
  `contextWindow` 返回模型窗口，`model.name` 使用 models.json 中的显示名。
- RPC `get_messages` 与 `messageCount` 不包含 system prompt。

## 三、仍保留的差异

| 项 | pi | pith | 说明 |
|---|---|---|---|
| `turn_start` 位置 | system/user 消息之前 | user 消息之后 | pith 的 turn 从真正请求 provider 开始；不影响字段 |
| `message_update` | 只有 `assistantMessageEvent` | 额外保留 `delta` | 兼容旧客户端；新代码应读 `assistantMessageEvent` |
| assistant `message_start.content` | 已预填当前内容 | 空数组 | 后续 delta 会补齐；消费者不应依赖 start 的内容 |
| assistant `message_end` | 带 `durationMs` / `rawStopReason` / `thinkingLevel` | 子集 | pith 的 provider 结果暂未携带这些元数据 |
| `tool_execution_end.result` | `{content, structuredContent}` | 完整 toolResult 消息 | pith 额外保留 `role`/`toolCallId`/`timestamp` |
| `agent_end` | `messages` + `willRetry` | 额外带 `reason` / `error` | 超集；旧客户端可继续用 `reason` |
| RPC `get_state` | 标准字段 | 额外 `sessionFile` / `cwd` / `sandbox` / `contextTokens` 等 | 超集，便于本地诊断 |

这些差异已记录在 golden 中；修改事件形状时 golden 必须显式更新。

## 四、Golden 测试

```bash
ctest --test-dir build -R golden --output-on-failure

# 有意修改事件形状时重新生成并人工 review diff
PITH_UPDATE_GOLDEN=1 ./build/tests/test_golden
```

golden 文件：

- `tests/golden/json_text.jsonl`：文本回复的完整 JSON 事件流。
- `tests/golden/json_tool.jsonl`：工具调用 + toolResult + 第二轮文本。
- `tests/golden/rpc_get_state.jsonl`：`get_state` 响应字段。

归一化只处理每次运行都会变化的字段：`timestamp`、`durationMs`、
`sessionId`、`sessionFile`、`cwd`、`leafId`。其余字段必须逐字节一致。

## 五、回归建议

- 新增事件字段时同时更新 `tests/golden/*.jsonl` 与本文差异表。
- 修改 RPC 响应时先跑 `test_rpc`，再跑 `test_golden`。
- 与 pi 对拍时固定 pi 版本；pi 升级后重新走一遍第一节流程。
