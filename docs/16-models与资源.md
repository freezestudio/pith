# models / skills / prompt templates

> M4：模型注册表、模型选择 CLI、skills 与 prompt templates，以及 provider 扩展
> （Responses/Gemini/Azure/Bedrock）。MCP 见 `docs/17-mcp模块.md`。

## 一、模型注册表

### 来源与优先级

1. 内置默认模型（`data/models.json`，由 `scripts/gen_models.py` 从 pi 的
   provider 目录生成，构建时按 60 KB 分片嵌入 C++；约 1350 个模型 / 40 个
   provider，覆盖 OpenAI、Anthropic、Gemini、DeepSeek、OpenRouter、Groq、
   Mistral、xAI、Together、Fireworks、Cerebras、HuggingFace、Ollama、LM Studio
   等；可在 models.json 覆盖）
2. `~/.pith/models.json`（或 `PITH_AGENT_DIR`）
3. `<cwd>/.pith/models.json`（同名 provider 覆盖前者；需要项目 trust）

pi 目录里没有的 provider 放在 `data/models.extra.json`（目前是 Mistral 的
OpenAI 兼容端点、Ollama、LM Studio）；同 provider/id 以 pi 目录为准。

```bash
scripts/gen_models.py            # 重新生成 data/models.json（自动定位已安装的 pi）
scripts/gen_models.py --check    # 校验仓库内数据是否最新
scripts/gen_models.py --pi-data <pi-ai/dist/providers/data>
```

### 支持的 models.json 子集

```json
{
  "providers": {
    "ollama": {
      "baseUrl": "http://localhost:11434/v1",
      "api": "openai-completions",
      "apiKey": "ollama",
      "models": [
        {
          "id": "qwen2.5-coder:7b",
          "name": "Qwen Coder",
          "contextWindow": 32768,
          "maxTokens": 4096,
          "reasoning": true,
          "input": ["text", "image"],
          "cost": {"input": 1.5, "output": 2.5, "cacheRead": 0.1, "cacheWrite": 0.2},
          "promptCache": {"short": 300, "long": 3600}
        }
      ]
    },
    "deepseek": {
      "baseUrl": "https://proxy.example.com",
      "apiKey": "$DEEPSEEK_PROXY_KEY"
    }
  }
}
```

- `api` 支持 `openai-completions`、`anthropic-messages`、`openai-responses`、
  `google-generative-ai`、`azure-openai-completions`、`azure-openai-responses`、
  `bedrock-converse-stream`；其他值会跳过并打印警告。
- provider 无 `models` 时，只覆盖已知 provider 的 `baseUrl` / `apiKey`。
- `apiKey` 支持字面量、`$ENV`、`${ENV}`、`!command`（执行命令取 stdout，
  去掉行尾换行；与本地配置同等信任级别）；`$$` / `$!` 分别转义 `$` / `!`。
- provider/model 级 `headers` 支持同样的取值规则，model 级同名头覆盖 provider；
  provider `authHeader: true` 时 API key 走 `Authorization: Bearer`。
- `baseUrl` 支持 `{ENV_NAME}` 占位符（Cloudflare 等）；请求前展开，缺少环境变量时
  报错并提示变量名。
- Anthropic 兼容端点按 pi 语义把 `baseUrl` 当作服务根路径，请求发往
  `{baseUrl}/v1/messages`；DeepSeek 的 Anthropic 端点需写
  `https://api.deepseek.com/anthropic`。
- 模型字段：`id`、`name`、`api`、`baseUrl`、`reasoning`、`contextWindow`、`maxTokens`、
  `input`（text/image）、`cost`（含 `tiers`）、`promptCache`、`thinkingLevelMap`、
  `compat`、`samplingParams`、`samplingParamsByThinkingLevel`、
  `inputLimits.maxRequestBytes`、`inputLimits.images.resize`、`headers`。
- provider 级 `modelOverrides`：按模型 ID 修改内置/已有模型的元数据，不替换 `models`
  列表；对象字段（`cost`/`promptCache`/`thinkingLevelMap`/`compat`）按字段合并，
  其他字段整体替换，未知 ID 忽略。
- `thinkingLevelMap` 把用户级别映射为 provider effort；值为 `null` 表示该级别不启用
  thinking：
  ```json
  "thinkingLevelMap": {"minimal": null, "low": "low", "medium": null,
                       "high": "high", "xhigh": null, "max": "max"}
  ```
- `compat` 支持会影响请求形状的子集：`supportsReasoningEffort`、
  `maxTokensField`（`max_tokens` / `max_completion_tokens`）、
  `requiresReasoningContentOnAssistantMessages`、`thinkingFormat`
  （`openai` / `deepseek` / `openrouter` / `zai` / `qwen` / `together` /
  `ant-ling` / `string-thinking`）、`supportsStore`、`supportsDeveloperRole`、
  `supportsUsageInStreaming`、`supportsStrictMode`、`supportsTemperature`、
  `forceAdaptiveThinking`、`sendSessionAffinityHeaders`、`sessionAffinityFormat`
  （`openai` / `openai-nosession` / `openrouter`）、`promptCacheKeyMode`
  （`auto` / `enabled` / `disabled`）、`supportsLongCacheRetention`。
- 会话亲和请求头把同一会话路由到同一后端，提升 prompt cache 命中。默认只有
  OpenRouter 端点开启（`x-session-id`）；其他端点需在 `compat` 里显式
  `sendSessionAffinityHeaders: true`。格式语义与 pi 一致：`openai` 发送
  `session_id` / `x-client-request-id` / `x-session-affinity`（Responses 为
  `session-id` + `x-client-request-id`），`openai-nosession` 省略 `session_id`，
  `openrouter` 只发送 `x-session-id`；Anthropic 使用 `x-session-affinity`
  或 `x-session-id`。会话 ID 取自会话文件 header 的 `id`，fork/切换会话后随之变化。
- OpenAI prompt cache：cache retention 非 none 时发送 `prompt_cache_key`（会话 ID
  截断到 64 个码点）。Chat Completions 的 `auto` 仅在 `api.openai.com` 或
  long + `supportsLongCacheRetention` 时发送；Responses 在 `disabled` 之外发送。
  long retention 且支持时追加 `prompt_cache_retention: "24h"`。
- OpenAI 兼容模型未写 `compat` 时按 pi 的 detectCompat 规则推断：DeepSeek /
  Z.ai / Together / Moonshot / NVIDIA / Cerebras / Cloudflare / OpenCode /
  Ant Ling 等走 `max_tokens` 且不发 `store`；OpenAI 使用
  `max_completion_tokens`、`store=false` 与 reasoning 模型的 `developer` 角色；
  thinking 格式按 provider 推断为 deepseek / zai / together / ant-ling /
  openrouter / openai。Mistral / Ollama / LM Studio 的内置条目显式关闭
  `store` 与 usage streaming。
- `samplingParams` 合并进 OpenAI 兼容请求体（最后写入，覆盖同名基础字段）；
  `samplingParamsByThinkingLevel` 按用户级别再覆盖一层。
- `inputLimits.maxRequestBytes` 限制序列化后的请求体大小，超限按 bad-request 处理。
- `inputLimits.images.resize`（`maxWidth` / `maxHeight` / `maxBytes` /
  `jpegQuality`）在请求前缩放图片块，规则与 pi 的 image-resize-worker 一致：
  超宽高先等比缩到上限；优先 PNG，其次 JPEG（quality、85、70、55、40）；
  `maxBytes` 指 base64 编码后的长度；仍超限则按 0.75 逐级缩小；只修改请求
  副本，会话里保留原图。需要构建时找到 libpng 与 libjpeg（`PITH_HAS_IMAGE_CODECS`）；
  缺失时跳过缩放，构建与其它功能不受影响。GIF/WebP 与 EXIF 方向暂不处理。
- 未知字段忽略；不支持的 api 模型不进入注册表。

### 虚拟模型（别名）

`models.json` 顶层可定义别名，`--model fast` / TUI 模型输入均可解析：

```json
{
  "virtualModels": {
    "fast": {"model": "groq/llama-3.3-70b-versatile", "thinking": "low",
             "fallbacks": ["ollama/llama3.1:8b"]},
    "smart": {"model": "anthropic/claude-sonnet-4-5", "thinking": "high"}
  }
}
```

- 别名只解析一层；目标缺失时回退到普通匹配。
- `thinking` 会覆盖目标模型默认 thinking 级别。
- 项目 `models.json` 可覆盖用户别名。
- `fallbacks` 在 provider 失败且尚未产生流式增量时按顺序切换；
  已输出增量或用户中止时不切换。
- 有 fallback 时前置 provider 快速失败（不消耗自身重试），重试留给最后一个；
  失败 provider 冷却 30s，期间后续请求直接使用下一个可用 provider。
- 错误按类别处理：`auth`/`bad-request`/`rate-limit`/`server-error`/`network`/
  `overloaded`；`aborted` 不触发 fallback。
- 切换时向 stderr 打印失败原因与 fallback 序号，便于排查 key/配额问题。
- fallback 模型不继承主模型的 `--api/--api-key/--base-url` 覆盖。

### 成本估算

`cost` 的单位是 **USD / 百万 token**。每次 provider 响应后，agent 会用当前模型单价计算并
写入 assistant message 的 `usage.cost`：

```json
"cost": {"input": 0.00042, "output": 0.00018, "cacheRead": 0.000003, "cacheWrite": 0.000001, "total": 0.000604}
```

- `input` 只含未命中缓存的输入 token；`cacheRead` / `cacheWrite` 按各自单价单独计费。
- 摘要与分支摘要请求同样按当前模型单价计费，写入 compaction / branch_summary entry。
- TUI 状态栏与 RPC `get_session_stats` 汇总 assistant message、compaction 与
  branch_summary 的 `cost.total`（`Session::usage_snapshot()`，线程安全）。
- 支持请求级阶梯价：`cost.tiers[].inputTokensAbove` 按总输入 token（input + cacheRead
  + cacheWrite）选择最高匹配档，整单按该档单价计费。
- 只做目录价估算：不支持 provider 回传的账单金额与 Anthropic 1h 缓存写入的 2x 输入价。
- 内置目录已带 pi 的目录价；models.json 未配置 `cost` 的自定义模型成本为 0。

### prompt cache 与 cache warming

`promptCache` 声明缓存条目的存活时间（秒）：

```json
"promptCache": {"short": 300, "long": 3600}
```

- Anthropic：`cache_control: {"type":"ephemeral"}` 打在 system、最后一个工具与最后一条
  user 消息上；`long` 档使用 `"ttl": "1h"`（要求模型支持 `promptCache.long`）。
- OpenAI 兼容 / DeepSeek / Gemini：使用 provider 的自动前缀缓存，不发送显式控制；
  usage 里的 `cacheRead` / `cacheWrite` 照常统计。
- 保留档位：

```bash
pith --cache-retention short   # none / short / long
# settings.json: {"cacheRetention": "short"}
```

  未显式设置时，Anthropic 或声明了 `promptCache` 的模型默认 `short`，其他模型默认 `none`。
  非 Anthropic provider 不发送显式缓存控制，但 provider 的自动前缀缓存仍然生效。
- 空闲预热：

```bash
pith --cache-warming idle      # off / idle / streaming，默认 idle
# streaming：只在工具执行期间预热，不在空闲时花钱
# settings.json: {"cacheWarming": "idle"}
```

  一轮 agent 结束后，若模型有 `promptCache` TTL、配置了 `cost`，且按 pi 的
  `evaluateCacheWarming` 估算能在下一次请求前省下至少 $0.05，则在该 TTL 的 90%（至少留
  10 秒）后用同一前缀重放一次 `max_tokens=1` 的请求，让缓存继续存活。
  TTL 不超过 10 秒不调度；真实请求开始前会取消预热；模型切换也会取消。
  预热任务会记录 provider 代次，切换后自动跳过；fallback provider 应答的一轮
  不调度预热（避免用 fallback 前缀去预热主 provider）。
- `cacheWarming` 支持 `off` / `idle` / `streaming`：`idle` 在空闲时预热，
  `streaming` 只在工具执行期间预热，避免空闲时持续花额度。成功预热会写入
  `usage` entry（`kind: "cache_warm"`），因此 TUI/RPC 的 token/cost 统计与
  pi 的 UsageEntry 一致。
- cache 命中率：TUI footer `CHxx.x%` = 最近一次请求的 `cacheRead /
  (input + cacheRead + cacheWrite)`；RPC `get_session_stats` 返回 `cacheHitRate`。

### 选择与优先级

| 来源 | 优先级 |
|---|---|
| `--api-key` | 最高 |
| models.json 的 `apiKey` | 次之 |
| 环境变量（按 provider 的默认变量，如 `GROQ_API_KEY` / `OPENROUTER_API_KEY`；Google 也接受 `GOOGLE_API_KEY`，Anthropic 也接受 `ANTHROPIC_API_KEY`） | 最后 |

未知 provider（自定义 models.json）回退顺序为 `OPENAI_API_KEY` → `DEEPSEEK_API_KEY`。

`--base-url`、`--api` 显式设置时覆盖模型元数据。上下文窗口默认取模型的
`contextWindow`，可用 `--context-window` 覆盖。

### CLI

```bash
pith --list-models
pith --list-models=sonnet
pith --provider anthropic --model claude-sonnet-4-5
pith --model deepseek/deepseek-flash:high
```

- `--model` 支持精确 ID、`provider/id`、id/name 子串与 `:thinking` 后缀。
- `--provider` 只过滤 provider；未给 `--model` 时选该 provider 的第一个模型。
- `--list-models` 输出 provider / model / context / max-out / thinking / images，
  列宽按内容自适应。
- 未配置 `settings.models` 时，Ctrl+P 只循环“可用”模型（auth.json / 环境变量 /
  自定义 apiKey，或本地 Ollama/LM Studio），与 pi 的 available models 语义一致；
  `/scoped-models` 保存后按保存的模式循环。
- TUI `/model` 列出/切换模型；RPC `set_model` + `get_available_models` 同样支持。

## 二、Skills

### 发现位置

- `~/.pith/skills/`
  - `<name>/SKILL.md`
  - 或直接的 `*.md`
- `<cwd>/.pith/skills/`（需要项目 trust）
- Agent Skills 位置（与 pi 一致）：
  - `~/.agents/skills/`（用户级，始终发现）
  - 从 cwd 向上到仓库根的 `.agents/skills/`（需要项目 trust；离 cwd 更近的同名
    skill 优先，仓库根之上的不加载）
- `--skill <path>`（文件或目录，可重复）
- 目录内递归发现含 `SKILL.md` 的子目录（跳过隐藏目录与 `node_modules`，最多 8 层）；
  给定目录顶层的 `*.md` 仍可作为独立 skill 加载。

frontmatter：

```markdown
---
name: pdf-tools
description: Extract text and tables from PDF files.
---

# PDF tools
...
```

- `name` 缺省用目录名/文件名；`description` 缺省取正文第一行。
- frontmatter 支持简单 `key: value`、引号值与 YAML 块标量（`|` / `>`）。
- 同名 skill 后加载的覆盖先加载的；优先级大致为 `--skill` > 项目 `.pith` >
  用户 `.pith` > 项目 `.agents` > 用户 `~/.agents`。
- `--no-skills` / `-ns` 关闭发现。

system prompt 增加 `<skills>` section，只包含 name/description/location，提示模型在任务
匹配时用 read 读取 SKILL.md。

### 强制加载

TUI / print / RPC 的 prompt 支持：

```
/skill:pdf-tools 重点看表格
```

展开为：

```text
<skill name="pdf-tools" location="/path/SKILL.md">
...正文...
</skill>

重点看表格
```

## 三、Prompt Templates

### 发现位置

- `~/.pith/prompts/*.md`
- `<cwd>/.pith/prompts/*.md`（需要项目 trust）
- `--prompt-template <path>`（文件或目录，可重复）

```markdown
---
description: Review staged changes
argument-hint: "[focus]"
---
Review the staged changes. Focus on ${1:-correctness}.
All args: $@.
```

- 命令名 = 文件名去掉 `.md`。
- 支持 `$1`…`$N`、`$@` / `$ARGUMENTS`、`${N:-default}`、`${@:-default}`。
- 参数按空白拆分，支持单/双引号。
- `--no-prompt-templates` / `-np` 关闭发现。

TUI / print / RPC 中输入 `/review src/api` 会在发送前展开为模板正文。未知 `/command`
保持原样交给 agent。

## 四、测试

```bash
./build/tests/test_models
./build/tests/test_resources
ctest --test-dir build --output-on-failure
```

覆盖：models.json 合并/项目覆盖、`$ENV`、provider/id、thinking 后缀、模糊匹配、
`--list-models` 搜索、skills frontmatter、模板参数替换、`/skill:` 展开、显式路径。

## 五、限制

- 更多专用 provider API、provider composer 未实现。
- 长尾 `compat`（mid-conversation 工具/系统消息、tool history、grammar tools 等）
  尚未实现；session affinity 与 OpenAI prompt cache key 已支持。
- 图片缩放只覆盖 PNG/JPEG，且依赖可选的 libpng/libjpeg；GIF/WebP 与 EXIF 方向未处理。
- 已有 `--models` 循环（TUI Ctrl+P）与 `/model`/RPC `set_model` 热切换。
- skills/templates 不跟随 Pi packages；没有 `/reload`。
- 项目 `.pith` 资源（`--inherit-pi-resources` 时可只读继承 `.pi`）已接入 trust 门控。
- MCP 见 `docs/17-mcp模块.md`（stdio 与 streamable HTTP 已实现）。
