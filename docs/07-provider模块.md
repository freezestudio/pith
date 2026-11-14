# provider：OpenAI / Anthropic / Gemini / Responses / Azure / Bedrock

> 目标：一次对话的完整链路——请求编码、流式解码、工具调用增量拼接、usage 统计，并把结果转成 pi 会话格式。
> 两个实现都只依赖 libcurl 与已有的 SSE 解析器，不引入 HTTP 库。

## 一、端点（实测环境：DeepSeek 2026-11）

| 实现 | 方法 | 默认 URL |
|---|---|---|
| OpenAI 兼容 | `POST` | `https://api.deepseek.com/chat/completions` |
| Anthropic 兼容 | `POST` | `https://api.deepseek.com/anthropic/v1/messages` |
| OpenAI Responses | `POST` | `https://api.openai.com/v1/responses` |
| Google Gemini | `POST` | `https://generativelanguage.googleapis.com/v1beta/models/{model}:streamGenerateContent?alt=sse` |
| Azure OpenAI Completions | `POST` | `{base}/chat/completions?api-version=v1` |
| Azure OpenAI Responses | `POST` | `{base}/responses?api-version=v1` |
| AWS Bedrock | `POST` | `https://bedrock-runtime.{region}.amazonaws.com/model/{model}/converse-stream` |

模型：内置 `deepseek-flash`、`deepseek-v4-pro`、`claude-sonnet-4-5`、`gemini-2.5-pro`；
其他模型通过 `models.json` 配置，`api` 可选
`openai-completions` / `anthropic-messages` / `openai-responses` / `google-generative-ai`。

鉴权：

- OpenAI：`Authorization: Bearer <key>`
- Anthropic：`x-api-key: <key>`（也接受 Bearer；本实现用 x-api-key）
- Anthropic 还需 `anthropic-version: 2023-06-01`（服务端目前忽略，但保留头）
- Google：`x-goog-api-key: <key>`
- OpenAI Responses：`Authorization: Bearer <key>`
- Azure：`api-key: <key>`；base 通常为 `https://<resource>.openai.azure.com/openai/v1`
- Bedrock：AWS SigV4（`AWS_ACCESS_KEY_ID`/`AWS_SECRET_ACCESS_KEY`/可选 session token）

## 二、流式格式差异

| 能力 | OpenAI 兼容 | Anthropic 兼容 |
|---|---|---|
| 分帧 | `data: {...}`，`data: [DONE]` 结束 | 命名事件，`message_stop` 结束 |
| 文本 | `choices[0].delta.content` | `content_block_delta` / `text_delta` |
| 思考 | `delta.reasoning_content` | `thinking_delta` + `signature_delta` |
| 工具开始 | `delta.tool_calls[i]`（`id`/`name`） | `content_block_start`（`tool_use`） |
| 工具参数 | `delta.tool_calls[i].function.arguments` 分片 | `input_json_delta.partial_json` 分片 |
| usage | 最后一个 chunk 的 `usage` | `message_start` + `message_delta` |
| 思考开关 | `thinking.type` / `reasoning_effort` | `thinking.type` / `output_config.effort` |

两边的工具参数都是**逐片 JSON 文本**，必须按 `index` 累加后再解析。DeepSeek 的 OpenAI 流会先发一个空参数的 `tool_calls` 头，再逐片发 `{"city":"北京"}` 这样的片段。

## 二之二、Gemini 与 Responses

### Google Gemini

- 请求体：`systemInstruction` + `contents`（user/model）+ `tools[].functionDeclarations` +
  `generationConfig`。
- toolResult 转成 `functionResponse`（成功 `{output}`，失败 `{error}`），连续结果合并进
  同一个 user turn。
- 流事件：`candidates[0].content.parts[]` 的 `text` / `thought` / `functionCall`，
  `usageMetadata` 提供 token。
- 工具参数一次给全，不需要增量拼接；本实现为每个调用生成 `call_google_N` id。

### Azure OpenAI

- 复用 OpenAI Completions / Responses 的请求体和流解析，只替换 URL 与鉴权头。
- `azure-openai-completions` / `azure-openai-responses` 两种 api 字符串。
- `api-version` 默认 `v1`，可用 `AZURE_OPENAI_API_VERSION` 覆盖。
- baseUrl 可由 models.json、`AZURE_OPENAI_BASE_URL` 或 `AZURE_OPENAI_RESOURCE_NAME` 提供。
- 当前只支持 v1 风格（deployment 放在请求体 `model`）；旧的
  `/openai/deployments/<name>/...` 路径未实现。

### AWS Bedrock

- 使用 Converse / ConverseStream API，请求体为 `system`/`messages`/`toolConfig`/`inferenceConfig`。
- 工具：assistant `toolUse` → user `toolResult`；连续 toolResult 合并到同一 user turn。
- 响应是 AWS eventstream 二进制分帧（不是 SSE）：解析 `contentBlockStart`、
  `contentBlockDelta`、`messageStop`、`metadata` 与异常事件。
- 凭证：环境变量或 `~/.aws/credentials` 的 profile（`AWS_PROFILE`），
  region 取 `AWS_REGION`/`AWS_DEFAULT_REGION`/`~/.aws/config`。
- 自包含 SHA-256/HMAC + SigV4，不依赖 OpenSSL。
- 模型通过 models.json 配置，`api: "bedrock-converse-stream"`，可带 `region`。

### OpenAI Responses

- 请求体：`instructions` + `input[]`；工具为 `{"type":"function",...}`；
  历史里的工具调用/结果转成 `function_call` / `function_call_output`。
- 流事件：
  - `response.output_text.delta`
  - `response.reasoning_summary_text.delta`（作为 thinking）
  - `response.output_item.added`（function_call）
  - `response.function_call_arguments.delta` / `.done`
  - `response.completed` / `response.incomplete` / `response.failed`
- `call_id` 用于关联工具结果；usage 读取 `input_tokens_details.cached_tokens`。

## 二之三、重试

四种 provider 共用同一套重试：408/409/429/5xx 与网络错误，尊重 `Retry-After`，
退避可被 abort 打断；已经向解析器交付数据的请求不重试。

## 三、公共 API

```cpp
#include "provider/provider.hpp"  // 或分别包含 openai/anthropic

pi::provider::Config config;
config.api_key = std::getenv("DEEPSEEK_API_KEY");
config.model = "deepseek-flash";

auto provider = pi::provider::make_openai_provider(config);
// 或 make_anthropic_provider / make_google_provider / make_responses_provider
// 或 make_provider(Api::..., config)

pi::provider::ChatRequest request;
request.system = "...";
request.messages = branch_messages;   // pi 会话的 message JSON 数组
request.tools = tools;                // name/description/parameters
request.thinking = true;
request.effort = "high";
request.max_tokens = 8192;

auto result = provider->chat(request, [](const StreamEvent& event) {
  // TextDelta / ThinkingDelta / ToolCallDelta / Stop / Error
});
```

- `chat()` 是阻塞调用；并发由 `pi::async::Runtime::on_pool` 负责。
- 第三个参数可传 `std::atomic_bool*` 取消，底层用 curl 进度回调中断。
- 非 2xx 抛 `std::runtime_error`，消息含状态码与响应体前 2 KB。
- 每个请求独立 easy handle，不共享连接。

## 四、usage 映射

| pi 字段 | OpenAI 兼容 | Anthropic 兼容 |
|---|---|---|
| `input` | `prompt_tokens - prompt_cache_hit_tokens` | `input_tokens` |
| `cacheRead` | `prompt_cache_hit_tokens` | `cache_read_input_tokens` |
| `cacheWrite` | — | `cache_creation_input_tokens` |
| `output` | `completion_tokens` | `output_tokens`（含 thinking） |
| `reasoning` | `completion_tokens_details.reasoning_tokens` | — |
| `totalTokens` | `total_tokens` | 四项相加 |
| `cost` | 0（DeepSeek 不返回价格） | 0 |

## 五、与 session 对接

`ChatResult::to_session_message(timestamp_ms)` 直接产出 pi 会话里的 assistant message：

```json
{
  "role": "assistant",
  "content": [
    {"type": "thinking", "thinking": "...", "thinkingSignature": "reasoning_content"},
    {"type": "text", "text": "..."},
    {"type": "toolCall", "id": "call_...", "name": "bash", "arguments": {"command": "ls"}}
  ],
  "api": "openai-completions",
  "provider": "deepseek",
  "model": "deepseek-flash",
  "usage": {"input": 10, "output": 5, "cacheRead": 4, "cacheWrite": 0,
            "reasoning": 2, "totalTokens": 15, "cost": {"total": 0}},
  "stopReason": "toolUse",
  "responseId": "...",
  "timestamp": 1763020802000
}
```

消息回放规则：

- OpenAI：assistant 的 thinking 放进 `reasoning_content`，toolCall 放进 `tool_calls`；toolResult 转成 `role: "tool"`。
- Anthropic：thinking 块必须带签名才会回放（缺签名直接跳过）；连续 toolResult 合并成一条 user 消息里的多个 `tool_result` 块。
- 坏参数（模型输出非法 JSON）保留原文，`parsed_arguments()` 返回 `{"__raw": "..."}` 交给工具层报错，不在 provider 内抛。

## 六、测试

```bash
# 离线：解析真实流片段、请求编码、会话消息转换
ctest --test-dir build --output-on-failure

# 真实 API（消耗额度，约 2-5 秒）
PI_CPP_LIVE_TESTS=1 DEEPSEEK_API_KEY=... ./build/tests/test_provider
```

2026-11-13 实测结果：

```
live openai 文本（527 ms）：你好
live openai 工具：get_weather {"city": "北京"}
live anthropic：thinking=51 字节, 工具=get_weather {"city": "上海"}
```

## 七、已知限制

- 重试已实现（408/409/429/5xx/网络）；流中已交付数据后不重试。
- Bedrock 只实现 Converse；InvokeModel、Anthropic 原生 Bedrock 请求体未做。
- 不计算 cost（DeepSeek 无价格接口）。
- 图片输入已按 OpenAI/Anthropic/Gemini 编码，但尚未用真实图片回归。
- Gemini 暂不发送 `thinkingConfig`（thinkingBudget），由服务端默认；`thoughtSignature` 暂不回放。
- OpenAI Responses 的 reasoning 只发送 `effort`，未处理加密 reasoning item 回放。
- OAuth 与更多 provider 未实现；Azure 只支持 v1 风格。
- 代理依赖 libcurl 的 `https_proxy` 环境变量。
- 非 2xx 响应体最多保留 64 KiB。
