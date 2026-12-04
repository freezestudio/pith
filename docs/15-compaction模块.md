# compaction：长会话与重试

> M3 目标：让 pith 能跑超过模型上下文的长任务。包含 token 估算、自动/手动压缩、
> 溢出与截断恢复，以及 provider 请求重试。

## 一、token 估算

`context/tokens` 的启发式与 pi 一致：

- 优先使用最近一条有效 assistant message 的 `usage.totalTokens`（或 input+output+cache）；
- 之后的消息按 **3.5 字符 / token** 估算；
- 计入 system prompt 与工具声明（JSON 文本）；
- `stopReason` 为 `aborted`/`error` 的 assistant usage 不采用。

RPC `get_state` / `get_session_stats` 会返回 `contextTokens`、`contextWindow` 与百分比。

## 二、设置

| 选项 | 默认 | 说明 |
|---|---|---|
| `--context-window <n>` | `1000000` | 模型上下文窗口（token） |
| `--reserve-tokens <n>` | `16384` | 触发压缩的预留空间 |
| `--keep-recent-tokens <n>` | `20000` | 压缩后保留的近期 token |
| `--no-auto-compact` | 开启 | 关闭自动压缩 |
| `--max-retries <n>` | `3` | provider 可重试错误的最大重试次数 |

触发条件：

```
contextTokens > contextWindow - reserveTokens
```

## 三、压缩流程

1. 取 `Session::context_path()`（已应用历史 compaction 的投影）。
2. 从末尾向前累计 token，找到第一个满足 `keepRecentTokens` 的 **user message** 作为切点，
   避免拆开 assistant toolCall 与 toolResult。
3. 将切点之前的消息序列化为文本（工具结果截断到 2000 字符），连同 pi 的结构化摘要
   prompt 发给模型；摘要请求不带工具，`thinking=false`。
   摘要请求带 `provider`/`model`/`sessionId` 元数据，并依次触发
   `context`、`before_provider_headers`、`before_provider_request` 钩子，
   与正式请求走同一套插件链。
   若只能落到 assistant 兜底切点且保留内容已接近原上下文，则跳过压缩并返回
   “压缩收益不足”，避免每轮重复发摘要请求。
4. 摘要成功后写入 `compaction` entry：

```json
{
  "type": "compaction",
  "id": "…",
  "parentId": "…",
  "timestamp": "…",
  "firstKeptEntryId": "abc123",
  "tokensBefore": 150000,
  "usage": {"input": 30000, "output": 1200, "totalTokens": 31200,
            "cost": {"input": 0.045, "output": 0.003, "cacheRead": 0, "cacheWrite": 0, "total": 0.048}},
  "summary": "## Goal\n…"
}
```

5. 之后的请求通过投影重建上下文：

```
[user: "The conversation history before this point was compacted into the following summary: …"]
+ firstKeptEntryId 起的保留 entry
+ compaction 之后的 entry
```

若 `firstKeptEntryId` 缺失或不在当前分支上（fork、切换分支、手工编辑会话
都会出现），投影退化为“摘要 + compaction 之后的 entry”，不会把压缩前的
全部历史重新塞回上下文（否则等于压缩失效并可能再次溢出）。

旧 entry 永久保留，可随时回放/审计。

## 四、触发场景

| 场景 | reason | 行为 |
|---|---|---|
| 请求前估算超阈值 | `threshold` | 自动压缩后继续本轮请求 |
| provider 报上下文溢出 | `overflow` | 压缩后重试同一轮一次 |
| 输出 `stopReason=length` 且无工具调用 | `overflow` | 压缩后重试一次 |
| RPC `compact` / TUI `/compact` | `manual` | 同步压缩并返回结果 |

每轮最多恢复一次，避免无限循环。

## 五、事件

```json
{"type":"compaction_start","reason":"threshold"}
{"type":"compaction_end","reason":"threshold","aborted":false,"willRetry":false,
 "result":{"summary":"…","firstKeptEntryId":"…","tokensBefore":150000,
           "estimatedTokensAfter":32000,"usage":{...}}}
```

失败时没有 `result`，带 `errorMessage`；中止时 `aborted=true`。
`estimatedTokensAfter` 是完整估算：system prompt + 工具声明 + 摘要 + 保留消息。

## 六、provider 重试

- 可重试：408、409、429、5xx、网络错误（未交付任何 2xx 数据）。
- 已向解析器交付过数据的请求不重试，避免重复文本/工具增量。
- 优先使用 `Retry-After` / `Retry-After-MS`，否则 0.5s 起指数退避（上限 8s，带抖动）；
  总上限 `max_retry_delay_ms`（默认 60s），睡眠可被 abort 打断。
- 成功/失败的重试对上层透明，不额外发事件。

## 六之一、agent 级自动重试

provider 内部重试耗尽后，AgentLoop 默认还会做最多 3 次自动重试：

- 仅重试尚未向 UI 交付任何增量（text/thinking/tool）的请求，避免重复输出。
- 退避从 1s 起指数增长，上限 30s；等待期间可被 `abort` 或 `abort_retry` 打断。
- **总预算**：`ProviderError` 说明 provider 层已按 `--max-retries` 重试过，这部分从
  agent 重试次数中扣除（默认 3 − 3 = 0），不会叠成 4×4 次请求；普通
  `std::runtime_error`（流解析等）仍由 agent 层兜底。
- 若错误带 `Retry-After`，实际等待不早于服务端要求（仍受 30s 上限约束）。
- 发出 `auto_retry_start` / `auto_retry_end` 事件；RPC 对应
  `set_auto_retry`、`abort_retry`。
- 上下文溢出恢复优先于自动重试；自动重试不会绕过 overflow 压缩逻辑。

## 六之二、分支摘要

`/tree` 切换到其它分支时，TUI 会对被放弃的分支生成 `branch_summary`：

- 被放弃区间 = 当前 leaf 到目标 leaf 的最近公共祖先之间的节点。
- 摘要请求使用与 compaction 相同的 summarization system prompt，`thinking=false`。
- 摘要成功后写入：

```json
{
  "type": "branch_summary",
  "id": "…",
  "parentId": "<目标 leaf>",
  "fromId": "<原 leaf>",
  "summary": "…",
  "usage": {...}
}
```

- 该 entry 成为新的 leaf，因此切换结果会持久化。
- 后续请求通过 `branch_summary` 注入一条 user 消息
  （`The following is a summary of a branch that this conversation came back from: …`）。
- Tab 直接切换时写入空 summary 的 `branch_summary`，仅用于持久化 leaf。
- `Session::set_leaf()` / `Session::append_branch_summary()` 提供底层能力；
  RPC `get_tree` 的 leafId 跟随当前 leaf。

## 七、RPC / TUI

RPC 新增：

| 命令 | 说明 |
|---|---|
| `compact` | `customInstructions` 可选；返回 summary/firstKeptEntryId/tokensBefore/estimatedTokensAfter/usage |
| `set_auto_compaction` | `{"enabled": true\|false}` |

`get_state` 增加 `autoCompactionEnabled`、`contextTokens`、`contextWindow`；
`get_session_stats` 增加 `contextUsage`。

TUI 斜杠命令：

- `/compact [instructions]`：手动压缩，输出 `tokens → tokens`
- `/session`：消息数、上下文占用/窗口/百分比、自动压缩开关

自动压缩时会显示 `… 正在压缩上下文 (threshold)` 与 `✓ 上下文已压缩: N → M`。

## 八、测试

```bash
./build/tests/test_compaction
./build/tests/test_provider
ctest --test-dir build --output-on-failure
```

覆盖：

- token 估算（usage 优先、trailing、system/tools）
- compaction 切点、摘要请求、entry 落盘、context_path 投影
- 自动阈值压缩、请求中包含摘要
- `stopReason=length` 恢复
- 上下文溢出异常恢复
- 429 + Retry-After 重试成功、400 不重试、已交付不重试

## 九、限制

- 摘要只保留一次历史；再次压缩会把上次摘要放进 `<previous-summary>` 后重新生成。
- 单轮内没有可切分的 user 消息（切点为 0）时无法压缩；单个超大工具结果导致的
  单轮溢出只能依赖模型自身窗口，无法通过 compaction 恢复。
- 上下文窗口来自 CLI/默认值，尚未接入模型目录（M4）。
- 压缩时从被摘要区间收集 `read`/`write`/`edit` 的文件清单，写入摘要
  prompt 的 `# Files Touched` 与 compaction entry 的
  `details.readFiles`/`details.modifiedFiles`；工具结果本身仍只保留文本，
  不生成逐工具的结构化摘要。
- 请求重试只覆盖 HTTP/传输层错误；流中途断流且已输出内容时不重试。
