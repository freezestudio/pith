# models / skills / prompt templates

> M4：模型注册表、模型选择 CLI、skills 与 prompt templates，以及 provider 扩展
> （Responses/Gemini/Azure/Bedrock）。MCP 见 `docs/17-mcp模块.md`。

## 一、模型注册表

### 来源与优先级

1. 内置默认模型（来自 `data/models.json`，构建时生成 C++ 字符串嵌入；
   覆盖 DeepSeek/Claude/Gemini/Groq/Mistral/xAI/Ollama/Together/Fireworks/Cerebras；
   可在 models.json 覆盖）
2. `~/.pith/models.json`（或 `PITH_AGENT_DIR`）
3. `<cwd>/.pith/models.json`（同名 provider 覆盖前者；需要项目 trust）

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
- 模型字段：`id`、`name`、`api`、`baseUrl`、`reasoning`、`contextWindow`、`maxTokens`、
  `input`（text/image）、`cost`（含 `tiers`）、`promptCache`、`thinkingLevelMap`、
  `compat`、`samplingParams`、`samplingParamsByThinkingLevel`、
  `inputLimits.maxRequestBytes`、`headers`。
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
  （`openai` / `deepseek` / `openrouter`）。
- `samplingParams` 合并进 OpenAI 兼容请求体（最后写入，覆盖同名基础字段）；
  `samplingParamsByThinkingLevel` 按用户级别再覆盖一层。
- `inputLimits.maxRequestBytes` 限制序列化后的请求体大小，超限按 bad-request 处理。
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
- 内置默认模型不带价格；没有在 models.json 配置 `cost` 时成本为 0。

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
pith --cache-warming idle      # off / idle，默认 idle
# settings.json: {"cacheWarming": "idle"}
```

  一轮 agent 结束后，若模型有 `promptCache` TTL、配置了 `cost`，且按 pi 的
  `evaluateCacheWarming` 估算能在下一次请求前省下至少 $0.05，则在该 TTL 的 90%（至少留
  10 秒）后用同一前缀重放一次 `max_tokens=1` 的请求，让缓存继续存活。
  TTL 不超过 10 秒不调度；真实请求开始前会取消预热；模型切换也会取消。
  预热任务会记录 provider 代次，切换后自动跳过；fallback provider 应答的一轮
  不调度预热（避免用 fallback 前缀去预热主 provider）。
- 只在 idle 模式做预热（没有 streaming 模式）；成功预热会写入 `usage` entry
  （`kind: "cache_warm"`），因此 TUI/RPC 的 token/cost 统计与 pi 的 UsageEntry 一致。
- cache 命中率：TUI footer `CHxx.x%` = 最近一次请求的 `cacheRead /
  (input + cacheRead + cacheWrite)`；RPC `get_session_stats` 返回 `cacheHitRate`。

### 选择与优先级

| 来源 | 优先级 |
|---|---|
| `--api-key` | 最高 |
| models.json 的 `apiKey` | 次之 |
| 环境变量（DEEPSEEK/ANTHROPIC/OPENAI） | 最后 |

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
- `--list-models` 输出 provider / model / context / max-out / thinking / images。
- TUI `/model` 列出/切换模型；RPC `set_model` + `get_available_models` 同样支持。

## 二、Skills

### 发现位置

- `~/.pith/skills/`
  - `<name>/SKILL.md`
  - 或直接的 `*.md`
- `<cwd>/.pith/skills/`（需要项目 trust）
- `--skill <path>`（文件或目录，可重复）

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
- 同名 skill 后加载的覆盖先加载的。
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

- 浏览器 PKCE OAuth、更多专用 provider API、虚拟模型/别名、provider composer 未实现。
- 更完整的 `compat`（store / usage streaming / tool history 等）与
  `inputLimits.images.resize` 未实现。
- 已有 `--models` 循环（TUI Ctrl+P）与 `/model`/RPC `set_model` 热切换。
- skills/templates 不跟随 Pi packages；没有 `/reload`。
- 项目 `.pith` 资源（`--inherit-pi-resources` 时可只读继承 `.pi`）已接入 trust 门控。
- MCP 见 `docs/17-mcp模块.md`（stdio 与 streamable HTTP 已实现）。
