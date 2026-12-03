# mcp：stdio / streamable HTTP 客户端

> 从 `mcp.json` 启动 stdio / streamable HTTP server，把 MCP tools 暴露给 agent，
> 并把 MCP prompts 暴露为斜杠命令。OAuth 尚未实现。
>
> 工具暴露：MCP 工具默认 `deferred`，不进入每次请求；模型通过内置 `tool_search`
> 按需加载。`--no-defer-mcp-tools` 可恢复全量声明（工具很多时会显著增加 token）。

## 一、配置

```json
{
  "mcpServers": {
    "filesystem": {
      "command": "npx",
      "args": ["-y", "@modelcontextprotocol/server-filesystem", "."],
      "env": {"API_KEY": "..."}
    },
    "docs": {
      "url": "https://example.com/mcp",
      "headers": {"Authorization": "Bearer ${DOCS_TOKEN}"}
    }
  }
}
```

来源与优先级：

1. `~/.pith/mcp.json`（或 `PITH_AGENT_DIR`）
2. `<cwd>/.pith/mcp.json`（需要项目 trust）

同名 server 由项目配置整体覆盖；项目条目只写 `enabled` 时仅覆盖开关：

```json
{"mcpServers": {"filesystem": {"enabled": false}}}
```

- `command` + `args` + `env`：stdio server。
- `url` + `headers`：streamable HTTP server；header 值支持 `${ENV}`。
- `enabled` 默认 `true`；旧 `type: "sse"` 会跳过并警告。
- `--no-mcp` 完全禁用。

HTTP URL 只接受 `https://`；`http://` 仅放行 loopback（`localhost` / `127.0.0.0/8`
/ `::1`），因为 `headers` 常带 bearer token。确需私网明文时设置
`PITH_ALLOW_INSECURE_MCP_HTTP=1`。

stdio server 子进程启动前会清空 `*_API_KEY` / `*_TOKEN` / `*_SECRET` /
`*_PASSWORD` / `*_CREDENTIAL*` 等环境变量，再应用配置里的 `env`；不要把
agent 的 provider 凭据隐式传给第三方 server。

## 二、协议

启动后执行：

1. `initialize`（protocolVersion `2024-11-05`、clientInfo `pith/0.1.0`）
2. `notifications/initialized`
3. `tools/list`（支持 `nextCursor` 分页）
4. 每个工具注册为 `mcp__<server>__<tool>`
5. `prompts/list`（声明 `prompts` capability 时，支持分页）
6. `tools/call` / `prompts/get` 按需调用

stdio 使用换行分隔 JSON-RPC；请求 id 自增，后台读线程按 id 关联响应，通知（无 id）忽略。
工具调用超时 300s，握手/列表 20s。

HTTP 使用 streamable HTTP：

- `POST <url>`，`Accept: application/json, text/event-stream`；
- 响应可能是 `application/json`，也可能是 SSE（`data:` 行）；
- `initialize` 响应中的 `Mcp-Session-Id` 会保存在后续请求头；
- 通知（initialized/cancelled）POST 后接受 202；
- 408/429/5xx 最多重试两次。

## 三、工具映射

- 名称：`mcp__<server>__<tool>`（保留原始字符）。
- 描述：MCP `description`，缺失时用默认文案。
- 参数：MCP `inputSchema` 直接作为 JSON Schema；缺失时用空 object schema。
- 返回值：
  - `content[].type=text` → 拼接文本
  - `image` → `[image: mime]` 占位（暂不支持多模态结果）
  - `resource` → 文本或 URI
  - `isError=true` → `ToolResult.is_error`
- 工具名冲突时保留第一个，并打印警告。
- MCP 工具自动进入 system prompt 的 `<tools>` 列表与 agent 工具注册表。

## 四、Prompts（斜杠命令）

声明 `prompts` capability 的 server，其 prompts 会出现在 `/` 补全里，命令名为：

```
/mcp__<server>__<prompt>
```

例如：

```text
 /mcp__fake__gr
 → /mcp__fake__greet <who> [style] — Greet someone [mcp:fake]
```

参数规则：

- 位置参数按 `prompts/list` 声明的顺序映射：`/mcp__fake__greet Ada brief`。
- 也支持 `key=value`：`/mcp__fake__greet who=Ada style=brief`。
- 必填参数缺失、未知参数、参数过多都会在发送前报错。
- 含空格的参数用引号：`/mcp__fake__greet "Ada Lovelace"`.

`prompts/get` 返回的 messages 会拼成一段带来源标记的文本再发送给模型：

```text
<mcp_prompt server="fake" name="greet">
[user]
Hello Ada (brief)
[assistant]
Hi!
</mcp_prompt>
```

- CLI `-p`、TUI 提交、TUI 运行中 steering、RPC `prompt`/`steer` 都走同一套展开逻辑。
- RPC `get_commands` 会列出 MCP prompt（`source: "mcp"`）。
- 命令名中的空格/斜杠/控制字符替换为 `_`；同名命令保留第一个并警告。

## 五、生命周期与取消

- stdio：每个 server 独立子进程（`setsid`），stdin/stdout 走管道；stderr 继承。
- HTTP：无长连接；每次请求独立 POST，session id 复用。
- `Manager` 由 Runtime 持有，进程退出时关闭 stdin、等待子进程，超时后 SIGKILL 进程组。
- 工具执行支持 `ToolContext.abort`：发送 `notifications/cancelled` 并返回错误。
- 启动失败、解析失败、工具列表失败只警告并跳过该 server，不影响主流程。

## 六、Resources

server 在 initialize 中声明 `resources` capability 时，自动注册三个只读工具：

| 工具 | 说明 |
|---|---|
| `list_mcp_resources` | 列出资源；可选 `server`/`cursor`，返回 JSON |
| `list_mcp_resource_templates` | 列出 URI 模板 |
| `read_mcp_resource` | 按 `server` + `uri` 读取；文本直接返回，二进制给占位说明 |

- 不指定 `server` 时聚合所有支持 resources 的 server，并为每个资源补充 `server` 字段。
- 读取结果支持 `contents[].text` 与 `contents[].blob`（二进制仅显示 mime/长度）。
- 这些工具标记为只读（当前 Tool 接口没有额外的 permission hint）。

## 七、CLI / 接口

```bash
pith --no-mcp
pith -p "用 mcp__filesystem__read_file 读取 README.md"
```

- print / json / rpc / tui 共用同一套 MCP 工具。
- RPC `get_state` 不单独列 MCP；工具通过 system prompt 与模型请求声明。
- MCP 工具默认 deferred：`tool_search` 激活后才进入下一轮请求；`/tools` 会标记
  `(deferred)`。resource 工具保持直接声明。
- TUI 中 MCP 工具与内置工具一样出现在 `⏺` 工具调用行。

### `pith mcp` 子命令

```bash
pith mcp list [--json] [--tools]          # 查看配置；--tools 会实际连接
pith mcp tools [server] [--json]          # 列出工具
pith mcp resources [server]               # 列出 resources / templates
pith mcp call <server> <tool> [json-args] # 直接调用工具
pith mcp add <server> -- <command> [args...]
pith mcp add <server> --url <url> [--header K=V]
pith mcp remove <server>                  # [-l] 操作 ./.pith/mcp.json
```

- 默认读写 `~/.pith/mcp.json`；`-l/--local` 使用 `./.pith/mcp.json`。
- `add` 支持 `--env K=V`、`--header K=V`、`--arg value`、`--command`；
  未识别的尾部参数会作为命令参数，便于 `pith mcp add x npx -y pkg`。
- `add` 保留已有条目的 `enabled` 与自定义字段；写入权限 `0600`。
- `list` 展示 disabled 条目与来源文件；`--tools` 连接后显示工具名，失败时退出码 1。
- `call` 失败（MCP `isError` 或连接错误）退出码 1，参数/用法错误退出码 2。
- 管理命令不检查项目 trust；运行时仍按 trust 规则决定是否加载项目配置。

## 八、测试

```bash
./build/tests/test_mcp
ctest --test-dir build --output-on-failure
```

测试使用 C++ 编写的假 stdio server 与本地 HTTP server，覆盖：

- initialize / tools/list / tools/call
- 工具名命名空间、inputSchema
- `isError` 映射
- `env` 传递
- 项目配置禁用/重新启用
- HTTP initialize/tools/list/tools/call（JSON 与 SSE 响应、session id）
- resources/list、resources/templates/list、resources/read 与三个通用工具
- prompts/list、prompts/get、多 role 消息拼接、参数映射与错误

真实冒烟：

```
$ pith -p "请调用 mcp__fake__echo ..."
echo: HELLO

# prompt 作为斜杠命令（请求体里是展开后的 <mcp_prompt> 文本）
$ pith -p "/mcp__fake__greet Ada brief"
Hello Ada (brief)
```

## 九、限制

- HTTP 只支持 streamable HTTP（POST + JSON/SSE 响应）；旧 SSE transport 不支持。
- 不支持 MCP sampling、roots、elicitation。
- prompts 在启动时发现，不处理 `listChanged` 通知；新增 prompt 需重启。
- prompts/get 在 TUI 主线程同步执行（20s 超时），过慢的 server 会短暂阻塞输入。
- `pith mcp` 未实现 OAuth 登录与 server 健康检查/自动重连。
- resources 只支持 list/templates/read；资源内容中的二进制不落盘。
- 不支持 OAuth；HTTP 鉴权仅静态/`${ENV}` headers。
- 工具结果只保留文本，图片以占位符表示。
- 未做 MCP server 健康检查/自动重连；stdio 进程崩溃或 HTTP 断连后该 server 的工具调用会失败。
- 项目 `.pith/mcp.json` 已接入项目 trust 门控。
