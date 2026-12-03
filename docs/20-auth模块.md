# auth：凭据存储与 OAuth

> `~/.pith/auth.json` 保存 provider API key / OAuth token；
> `pith auth` 提供 list/check/login/refresh/logout。已实现 GitHub Copilot
> 设备码登录与 Anthropic（Claude Pro/Max）浏览器授权码 + PKCE，均自动刷新。

## 一、优先级

1. `--api-key`
2. `models.json` 的 `apiKey`
3. `auth.json`
4. 环境变量（`DEEPSEEK_API_KEY`、`ANTHROPIC_API_KEY`、`OPENAI_API_KEY` 等）

## 二、auth.json 格式

```json
{
  "deepseek": {"type": "api_key", "key": "sk-..."},
  "openai": {"type": "api_key", "key": "$OPENAI_API_KEY"},
  "github-copilot": {
    "type": "oauth",
    "access": "copilot-token;proxy-ep=proxy.individual.githubcopilot.com;...",
    "refresh": "github-access-token",
    "expires": 1900000000000,
    "baseUrl": "https://api.individual.githubcopilot.com"
  },
  "custom-oauth": {
    "type": "oauth",
    "access": "...",
    "refresh": "...",
    "expires": 1900000000000,
    "tokenUrl": "https://example.com/oauth/token",
    "clientId": "my-client"
  },
  "anthropic": {
    "type": "oauth",
    "access": "sk-ant-oat01-...",
    "refresh": "sk-ant-ort01-...",
    "expires": 1900000000000,
    "oauth": "anthropic",
    "tokenUrl": "https://platform.claude.com/v1/oauth/token",
    "clientId": "9d1c250a-e61b-44d9-88ed-5944d1962f5e"
  }
}
```

- `key` 支持字面量、`$ENV`、`${ENV}`、`$$`（转义为 `$`）。
- `type` 缺省为 `api_key`。
- `expires` 按毫秒解析；小于 `1e10` 时按秒处理。
- `baseUrl` 会覆盖 models.json / 内置的 provider base URL（除非显式 `--base-url`）。
- 写入采用同目录临时文件（创建时即 `0600`）+ `fsync` + 原子 `rename`；
  不会出现默认 umask 下的短暂可读窗口，并发刷新也不会互相截断。

## 三、刷新

- 过期前 60 秒或 `access` 为空时，`resolve_auth_credential` 自动刷新并写回 auth.json。
- GitHub Copilot：用 `refresh`（GitHub token）请求
  `https://api.<domain>/copilot_internal/v2/token`，新 token 的 `proxy-ep`
  会推导 API base URL。
- Anthropic：provider 为 `anthropic`（或 `claude`）时用 JSON
  `grant_type=refresh_token` 请求 `tokenUrl`（默认
  `https://platform.claude.com/v1/oauth/token`），支持新的 `refresh_token`
  与 `expires_in`；可用 `PITH_ANTHROPIC_TOKEN_URL` 覆盖端点。
- 通用 OAuth：条目带 `tokenUrl` + `clientId` 时使用标准
  `grant_type=refresh_token`；支持返回新的 `refresh_token` 与 `expires_in`。
- 手动刷新：`pith auth refresh <provider>`。

## 四、命令

```bash
pith auth list
pith auth check [provider]
pith auth login <provider>
pith auth refresh <provider>
pith auth logout <provider>
```

- `login github-copilot`（或 `copilot`）：GitHub 设备码流程，打印
  `verification_uri` 与 `user_code` 后轮询；企业版用
  `PITH_COPILOT_ENTERPRISE=github.example.com`。
- `login anthropic`（或 `claude`）：Claude Pro/Max 浏览器登录。
  - 生成 PKCE（S256）并启动 `127.0.0.1:53692` 回调服务器；端口被占用时
    自动改用随机端口（Anthropic 接受任意 loopback 端口）。
  - 打印授权 URL；在浏览器完成后由回调自动换取 token。
  - 回调服务器无法启动或设置 `PITH_OAUTH_PASTE=1` 时，改用复制码模式：
    登录后把 `code` / `code#state` / 完整回调 URL 粘贴到终端；回传的
    `state` 必须与本次登录生成的一致（浏览器回调同样如此），缺失或不匹配
    会直接拒绝，防止 login CSRF。
  - `PITH_ANTHROPIC_AUTHORIZE_URL` / `PITH_ANTHROPIC_TOKEN_URL` 可覆盖端点
    （测试或自建代理）。
- 其他 provider：读取 `PITH_API_KEY` 或交互输入 API key。
- `list` 只显示类型、来源与 valid/expired，不打印密钥。
- `check` 同时检查 `auth.json`（会触发必要的刷新）与 `PITH_API_KEY` /
  provider 对应环境变量；显示 `OK (oauth)` / `OK (env)` / `MISSING`。
  任一指定 provider 缺失时退出码为 1；无参数且 `auth.json` 缺失也返回 1。

## 五、GitHub Copilot 运行时

- provider id 使用 `github-copilot`；`models.json` 只需列出模型 id：
  ```json
  {"providers": {"github-copilot": {"models": [{"id": "gpt-4o"}]}}}
  ```
- 内置默认 API 为 `openai-completions`，base URL 会被 token 推导值覆盖。
- 自动附加请求头：`Editor-Version`、`Editor-Plugin-Version`、
  `Copilot-Integration-Id`、`X-GitHub-Api-Version`、`X-Initiator`、
  `Openai-Intent`、`User-Agent: GitHubCopilotChat/...`。
- Copilot 的 anthropic-messages 模型使用 Bearer 认证，但当前未做端到端验证。

## 六、Anthropic OAuth 运行时

- `auth.json` 的 `anthropic` 条目为 OAuth 时，Anthropic Messages 请求使用
  `Authorization: Bearer <access>`（不再用 `x-api-key`）。
- access token 含 `sk-ant-oat`（pi 的 `isOAuthToken` 规则）时同样按 OAuth
  处理，因此 `ANTHROPIC_OAUTH_TOKEN` 也能直接使用。
- `ANTHROPIC_AUTH_TOKEN` 作为普通 Bearer（代理/网关）使用，不追加身份块。
- 自动追加 Claude Code 身份头：`user-agent: claude-cli/...`、`x-app: cli`、
  `anthropic-dangerous-direct-browser-access: true`、`anthropic-beta:
  claude-code-20250219,oauth-2025-04-20`（用户自定义 `anthropic-beta`
  优先，不覆盖）。
- system prompt 第一段替换为
  `You are Claude Code, Anthropic's official CLI for Claude.`，真实 system
  prompt 作为第二段；两段都带 cache_control（按 cache retention）。
- API key 登录仍走 `x-api-key`；`ANTHROPIC_AUTH_TOKEN` 也可作为 Bearer。

## 七、限制

- 设备码流程只实现 GitHub Copilot；其他 OAuth provider 需手写 auth.json 或
  通用 `tokenUrl`/`clientId` 刷新配置。
- 未实现动态客户端注册、OpenAI ChatGPT OAuth 与 Radius 网关登录。
- 浏览器登录不做 provider 侧 scope/账号校验；登录成功后由首次请求暴露权限问题。
- 项目级 auth.json 不读取，仅使用 agent 目录。
- 自动刷新在解析凭据时同步进行；刷新失败且 access 已过期时视为缺失。
