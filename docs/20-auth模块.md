# auth：凭据存储与 OAuth

> `~/.pi/agent/auth.json` 保存 provider API key / OAuth token；
> `pith auth` 提供 list/check/login/refresh/logout。已实现 GitHub Copilot
> 设备码登录与自动刷新；浏览器授权码 + PKCE 尚未实现。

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
  }
}
```

- `key` 支持字面量、`$ENV`、`${ENV}`、`$$`（转义为 `$`）。
- `type` 缺省为 `api_key`。
- `expires` 按毫秒解析；小于 `1e10` 时按秒处理。
- `baseUrl` 会覆盖 models.json / 内置的 provider base URL（除非显式 `--base-url`）。
- 文件写入时权限设为 `0600`。

## 三、刷新

- 过期前 60 秒或 `access` 为空时，`resolve_auth_credential` 自动刷新并写回 auth.json。
- GitHub Copilot：用 `refresh`（GitHub token）请求
  `https://api.<domain>/copilot_internal/v2/token`，新 token 的 `proxy-ep`
  会推导 API base URL。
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
- 其他 provider：读取 `PITH_API_KEY` 或交互输入 API key。
- `list` 只显示类型、来源与 valid/expired，不打印密钥。
- `check` 会触发必要的刷新；显示 `OK (oauth)` / `MISSING`。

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

## 六、限制

- 设备码流程只实现 GitHub Copilot；其他 OAuth provider 需手写 auth.json 或
  通用 `tokenUrl`/`clientId` 刷新配置。
- 浏览器授权码 + PKCE、动态客户端注册、`!command` 凭证代理未实现。
- 不做 provider 侧 scope/账号校验；登录成功后由首次请求暴露权限问题。
- 项目级 auth.json 不读取，仅使用 agent 目录。
- 自动刷新在解析凭据时同步进行；刷新失败且 access 已过期时视为缺失。
