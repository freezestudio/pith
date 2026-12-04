# cli：print / json 模式

> 把 session + agent + provider + 工具收成一个可脚本化的命令行。终端下默认进入 TUI；
> `-p` 强制一次性输出，管道/非 TTY 自动走 print。

## 一、用法

```bash
# 交互模式（TTY 默认；prompt 作为初始消息发送）
pi
pith "解释一下 src/agent/loop.cpp"

# 一次性问答
pith -p "解释一下 src/agent/loop.cpp"

# 附带文件内容（@file 由 shell 作为独立参数传入）
pith @README.md "总结这个项目"

# 指定/创建会话并命名
pith --session-id demo-001 --name "Refactor auth" "继续这个任务"

# 管道输入
git diff | pith "总结这个改动"

# 只读审查：只允许 read/grep/find/ls
pith --tools read,grep,find,ls -p "审查 src/ 的代码"

# 禁用危险命令
pith --exclude-tools bash,write,edit -p "分析这个仓库"

# 事件流（给脚本/上层 UI）
pith --mode json "用 bash 执行 pwd"

# 继续当前目录最近的会话
pith -c "继续刚才的任务"

# 交互式选择会话
pith -r

# 指定已有的会话文件（路径必须存在；新建会话用默认路径或 --session-dir）
pith --session /tmp/existing.jsonl "继续刚才的任务"

# 列出当前目录的会话
pith --list-sessions
```

### 子命令

```bash
pith doctor [--json] [--strict] [--fix] [--init-settings] [--fix-trust] [--fix-settings]
pith doctor --fix-all               # 目录 + 损坏 settings/信任库一次修复
                                  # --fix 创建目录，--init-settings 写默认设置，
                                  # --fix-trust/--fix-settings 备份并重建损坏文件
pith plugin doctor [--json] [--strict]
pith plugin keygen/sign/trust
pith sign <file> --key <key.json> # 发布产物 Ed25519 签名
pith verify <file> --sig <sig.json> --key <key.json|pub>
pith update [--url <url>] [--json] # 检查发布源最新版本（不自动替换）
pith auth / mcp / migrate / plugin
pith <command> --help              # 每个子命令都支持 --help / -h
```

子命令前只允许 `--agent-dir` / `--cwd`（用于在启动前指定 agent 目录或切换
工作目录）；其他全局选项必须放在子命令之后。例如 `pith --model x mcp list`
会明确报错，而不是把 `mcp list` 当成 prompt；`-p/--print` 等显式 print 模式
不参与该检查。

`pith update` 只读检查：发布源由 `--url` 或 `PITH_UPDATE_URL` 提供，支持
Gitea/GitHub release JSON（按当前平台匹配 `pith-<ver>-<os>-<arch>.tar.gz`）
或自定义 `{"version","url","sha256","notes"}`；不会下载或替换二进制。
`pith doctor` 只做本地检查，不发起网络请求、不修改文件；有 error 时始终退出
码 1，`--strict` 再把 warning 也视为失败，适合 CI/启动前自检。

## 二、选项

| 选项 | 说明 |
|---|---|
| `-p, --print` | print 模式（默认）；不会覆盖显式 `--mode json` |
| `--mode <print\|json\|rpc\|tui>` | 输出模式；rpc 见 `docs/11-rpc模块.md`，tui 见 `docs/12-tui模块.md` |
| `--tui-mode <regular\|fullscreen>` | TUI 模式，默认 fullscreen；settings.tuiMode 可设置 |
| `--api <openai\|anthropic\|openai-responses\|google\|azure-*\|bedrock>` | 协议；默认由模型元数据决定 |
| `--provider <name>` | provider 过滤 |
| `--model <id\|provider/id>` | 模型，支持 `:thinking` 与模糊匹配 |
| `--models <patterns>` | Ctrl+P 循环集合，逗号分隔，支持 `*`/`?` 与子串 |
| `--list-models[=search]` | 列出可用模型 |
| `--export`, `--export-html <session>` | 导出会话为 HTML；位置参数可指定输出路径 |
| `--base-url <url>` | 默认 `https://api.deepseek.com` |
| `--api-key <key>` | 覆盖 models.json / auth.json / 环境变量 |
| `--system-prompt <text>` | 替换默认 system preamble |
| `--append-system-prompt <text>` | 追加系统提示，可重复 |
| `--system <text>` | `--append-system-prompt` 的旧别名 |
| `--no-context-files`, `-nc` | 不加载 AGENTS.md / CLAUDE.md |
| `--skill <path>` | 加载 skill 文件/目录（可重复） |
| `--no-skills`, `-ns` | 关闭 skills 发现 |
| `--extension`, `-e <path>` | 加载 JSON 扩展文件/目录（可重复） |
| `--no-extensions`, `-ne` | 关闭扩展目录发现（显式 `-e` 仍加载） |
| `--theme <path>` | 加载主题文件/目录（可重复） |
| `--use-theme <name>` | 选择主题名（dark/light/自定义） |
| `--no-themes` | 关闭主题目录发现 |
| `--keybindings <path>` | 加载 keybindings.json（可重复） |
| `--no-keybindings` | 关闭 keybindings 文件发现 |
| `--prompt-template <path>` | 加载模板（可重复） |
| `--no-prompt-templates`, `-np` | 关闭模板发现 |
| `--no-mcp` | 不启动 MCP servers |
| `--approve`, `-a` | 信任本次运行的项目 `.pith` / `.pi`（继承时）/ AGENTS 资源 |
| `--no-approve`, `-na` | 忽略项目本地资源 |
| `--no-tools`, `-nt` | 禁用所有工具 |
| `--no-builtin-tools`, `-nbt` | 禁用内置工具，保留 MCP/自定义工具 |
| `--tools`, `-t <list>` | 工具白名单，逗号分隔；支持 `*`/`?` 与 `+name`/`-name` |
| `--exclude-tools`, `-xt <list>` | 工具黑名单，作用于全部工具 |
| `--tool-execution <mode>` | 整批工具执行方式：`parallel`（默认）/ `sequential` |
| `--cache-retention <mode>` | prompt cache 档位：`none` / `short` / `long` |
| `--cache-warming <mode>` | 缓存预热：`off` / `idle` / `streaming`（默认 `idle`；`streaming` 只在工具执行期间预热） |
| `--permission-mode <mode>` | 工具权限默认模式：`allow` / `ask` / `deny`（默认 `allow`） |
| `--sandbox <mode>` | 工作区沙箱：`off` / `workspace`（默认 `off`） |
| `--no-defer-mcp-tools` | MCP 工具直接声明；默认由 `tool_search` 按需加载 |
| `--no-thinking` | 关闭思考模式 |
| `--thinking <level>` | `off/minimal/low/medium/high/xhigh/max`；`minimal/low` 映射 low，`xhigh/max` 映射 max |
| `--effort <level>` | `--thinking` 的别名，默认 `high` |
| `--max-turns <n>` | agent 最大轮数；0 表示不限，默认 0 |
| `--context-window <n>` | 上下文窗口 token，默认 1000000 |
| `--reserve-tokens <n>` | 压缩触发预留，默认 16384 |
| `--keep-recent-tokens <n>` | 压缩保留近期 token，默认 20000 |
| `--no-auto-compact` | 关闭自动压缩 |
| `--max-retries <n>` | provider 重试次数，默认 3 |
| `--cwd <dir>` | 工具与相对路径基准目录 |
| `--session <path\|id>` | 指定已有会话文件或文件名/ID 子串；不存在会报错 |
| `--session-id <id>` | 使用当前目录中指定 ID 的会话，不存在则创建（只允许字母/数字/`-_.`） |
| `--name`, `-n <name>` | 设置会话显示名；空字符串清除 |
| `-c, --continue` | 继续当前目录最近的会话 |
| `-r, --resume` | 交互式选择当前目录的会话（TUI，↑/↓ + Enter） |
| `--fork <path\|id>` | 复制会话到当前目录并继续（新 id/cwd） |
| `--no-session` | 临时会话，退出时删除文件 |
| `--session-dir <dir>` | 会话根目录，默认 `<agent-dir>/sessions` |
| `--agent-dir <dir>` | pith agent home，默认 `~/.pith`（`PITH_AGENT_DIR` 可覆盖） |
| `--compat-pi` | 使用 pi 的 `~/.pi/agent` 与项目 `.pi` 目录（兼容旧行为） |
| `--inherit-pi-resources` | 只读继承 pi 的 skills/prompts/themes/keybindings |
| `--no-inherit-pi-resources` | 关闭 settings 中的 `inheritPiResources` |
| `--list-sessions` | 列出当前目录的会话文件 |
| `--selftest` | 内部冒烟（SSE / UTF-8 / stdexec） |
| `-h, --help` / `-v, --version` | 帮助 / 版本 |

### 会话恢复语义

- `--session`、`-c`、`-r`、TUI `/resume` 会从会话中恢复最后一次
  `model_change` 与 `thinking_level_change`。
- `--name` / TUI `/name` / RPC `set_session_name` 写入 `session_info` entry；
  最新一条生效，空名称表示清除。
- `--session-id` 优先复用当前目录中同 ID 会话，否则创建新会话。
- CLI 显式 `--model/--provider/--thinking/--effort/--no-thinking` 优先于会话记录。
- `/new` 与 `/fork` 保留当前 TUI 的模型与 thinking。

### settings / trust

- `~/.pith/settings.json` 支持 `defaultProvider`、`defaultModel`、
  `defaultThinkingLevel`、`tuiMode`、`toolExecution`、`steeringMode`、`followUpMode`、
  `hideThinkingBlock`、`cacheRetention`、`cacheWarming`、`permissions`（default/tools）、`sandbox`、
  `inheritPiResources`、`theme`、`extensions`（路径数组）、`models`（Ctrl+P 循环集合）。
  `steeringMode`/`followUpMode` 取 `all` 或 `one-at-a-time`（默认逐条）。CLI 与会话记录优先于 settings。
- `~/.pith/trust.json` 为 `{"<绝对路径>": true|false}`，从 cwd 向上取最近条目。
- 项目存在 `.pith`（或继承的 `.pi`）配置或 AGENTS/CLAUDE 时，默认不加载；使用 `--approve` 或 TUI
  `/trust` 保存信任后重启。
- `--no-approve` 强制忽略项目资源。

### auth 凭据

- 优先级：`--api-key` > models.json `apiKey` > `~/.pith/auth.json` > 环境变量。
- `pith auth list` / `check` / `login <provider>` / `refresh <provider>` / `logout <provider>`。
- auth.json 支持 `api_key` 与 `oauth`；OAuth 过期前自动刷新（Copilot 或通用 tokenUrl/clientId）。
- `login github-copilot` 使用设备码；其他 provider 输入 API key。
- Copilot 的 baseUrl 由 token 推导，并自动附加 Copilot 请求头。

### `@file` 参数

- 位置参数中以 `@` 开头且长度大于 1 的项按文件处理，例如
  `pith @README.md @src/main.cpp "总结"`。
- 文本文件内容以 `<file name="绝对路径">\n内容\n</file>` 注入；
  图片（png/jpeg/gif/webp）转为 image block；空文件跳过。
- 图片上限：单张 8 MiB，一次最多 8 张；非图片二进制仍报错。
- print / json / tui 支持；RPC 模式直接报错（与原生 pi 一致）。

## 三、会话路径（与 pi 一致）

```
~/.pith/sessions/--home-freeze-Codes-pith--/2026-11-13T08-42-33-107Z_<uuid>.jsonl
```

- 目录名 = cwd 去掉开头 `/`、`/` 换成 `-`、前后加 `--`。
- 文件名 = UTC 时间戳（`:` 和 `.` 换成 `-`）+ `_` + UUID + `.jsonl`。
- `-c` 取该目录下文件名最大的会话（时间戳前缀可排序）。

因此 pith 与 pi 可以互相接手同一份会话文件；`session` 模块保证读写逐字节兼容。

## 四、json 模式事件

每行一个 JSON 对象，事件形状与 pi 的 `--mode json` 对齐（细节与差异见
`docs/31-JSON与RPC对拍.md`）：

```json
{"type":"session","version":3,"id":"...","timestamp":"...","cwd":"..."}
{"type":"agent_start"}
{"type":"message_start","message":{"role":"system","content":"","sections":{...}}}
{"type":"message_end","message":{"role":"system","content":"","sections":{...}}}
{"type":"message_start","message":{"role":"user","content":[...]}}
{"type":"message_end","message":{"role":"user","content":[...]}}
{"type":"turn_start","turn":0}
{"type":"message_start","message":{"role":"assistant","content":[]}}
{"type":"message_update","assistantMessageEvent":{"type":"text_start",...}}
{"type":"message_update","assistantMessageEvent":{"type":"text_delta","delta":"..."},"delta":{...}}
{"type":"message_update","assistantMessageEvent":{"type":"toolcall_start",...}}
{"type":"message_update","assistantMessageEvent":{"type":"toolcall_delta","delta":"{\"comm"}}
{"type":"message_update","assistantMessageEvent":{"type":"toolcall_end","toolCall":{...}}}
{"type":"message_update","assistantMessageEvent":{"type":"text_end","content":"..."}}
{"type":"message_end","message":{"role":"assistant","content":[...],"usage":{...},"stopReason":"toolUse"}}
{"type":"tool_execution_start","toolCallId":"...","toolName":"bash","args":{"command":"pwd"}}
{"type":"tool_execution_end","toolCallId":"...","toolName":"bash","result":{...},"isError":false,"durationMs":1}
{"type":"message_start","message":{"role":"toolResult",...}}
{"type":"message_end","message":{"role":"toolResult",...}}
{"type":"turn_end","message":{...},"toolResults":[...]}
{"type":"agent_end","reason":"completed","messages":[...],"willRetry":false}
{"type":"agent_settled","aborted":false}
```

- `delta` 是旧版兼容字段；新客户端应优先读 `assistantMessageEvent`。
- `agent_end.reason`：`completed` / `aborted` / `error`；pi 只有 `messages` /
  `willRetry`，pith 额外保留 `reason`/`error`。
- 事件 golden 在 `tests/golden/*.jsonl`，用 `PITH_UPDATE_GOLDEN=1` 显式更新。

## 五、退出码

| 码 | 含义 |
|---|---|
| 0 | 完成 |
| 1 | provider/工具/会话错误，或 `--continue` 找不到会话 |
| 2 | 参数错误、缺少 prompt、缺少 API key |
| 130 | 被 SIGINT 中止 |

SIGINT 通过 `AgentLoop::abort()` 取消当前请求或工具，已产生的消息仍会保留在会话里。

## 六、测试

```bash
ctest --test-dir build --output-on-failure   # 含 cli 参数与路径单测

# 真实运行
DEEPSEEK_API_KEY=... ./build/pith --session-dir /tmp/pi-sessions -p "只回复：你好"
```

2026-11-13 实测：

```
$ ./build/pith --session-dir /tmp/opencode/pi-sessions -p "只回复两个字：你好"
你好

$ ./build/pith --mode json --no-thinking -p "只回复：OK"
{"type":"agent_start"}
{"type":"message_end","message":{"role":"user",...}}
{"type":"turn_start","turn":0}
...
{"type":"agent_end","reason":"completed"}

$ ./build/pith --cwd /tmp/opencode/cli-work -p "用 bash 执行 pwd..."
/tmp/opencode/cli-work

$ ./build/pith --continue -p "上一轮我让你执行了什么命令？"
pwd
```

## 七、限制

- 交互界面用 `--mode tui`；stdin/stdout 都是 TTY 时默认进入，带 prompt 会作为初始消息发送。
  `-p` 强制 print/non-interactive。
- 没有会话选择器（`--resume` 的交互列表），只能 `-c` 或显式 `--session`。
- `--mode json` 已与 pi 逐字段对拍并有 golden；剩余差异（`turn_start` 位置等）
  见 `docs/31-JSON与RPC对拍.md`。
- 每次 print/json 运行只处理一轮用户输入；长驻双向控制用 `--mode rpc`，交互式 REPL 用 `--mode tui`。
