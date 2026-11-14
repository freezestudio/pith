# auth：凭据存储

> `~/.pi/agent/auth.json` 保存 provider API key / OAuth access token；
> `pith auth` 提供 list/check/login/logout。OAuth refresh 尚未实现。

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
  "example-oauth": {
    "type": "oauth",
    "access": "...",
    "refresh": "...",
    "expires": 1900000000000
  }
}
```

- `key` 支持字面量、`$ENV`、`${ENV}`、`$$`（转义为 `$`）。
- `type` 缺省为 `api_key`。
- `oauth` 使用 `access`；已过期且无 refresh 时视为缺失。
- 文件写入时权限设为 `0600`。

## 三、命令

```bash
pith auth list
pith auth check [provider]
pith auth login <provider>     # PITH_API_KEY 或交互输入
pith auth logout <provider>
```

`list` 只显示类型与来源（literal/env/oauth），不打印密钥。

## 四、限制

- OAuth 刷新流程未实现；过期 token 需要重新登录。
- `auth login` 目前只写 API key，不做 provider 校验。
- 不支持 auth.json 的 `!command` 或外部凭证代理。
- 项目级 auth.json 不读取，仅使用 agent 目录。
