# context：system prompt 与转录对齐

> M1 目标：让 pith 的提示词结构、项目指令发现与 pi 一致，并把它们持久化进会话。
> 这样模型行为、会话迁移和后续 skills/prompt templates 都有统一挂载点。

## 一、system prompt 结构

每次运行按固定顺序构建 sections：

| section | 内容 |
|---|---|
| `preamble` | 角色定义（可用 `--system-prompt` 替换） |
| `tools` | 已注册工具的一行摘要 |
| `rules` | 工具使用规则（read/edit/write 等）+ 通用规则 |
| `addendum` | `--system` / `--append-system-prompt` 追加内容（可选） |
| `project_context` | `AGENTS.md` / `CLAUDE.md` 内容（可选） |
| `skills` | 可用 skills 的 name/description/location（可选） |
| `cwd` | 当前工作目录 |

- `preamble` 为无标签文本，其余 section 用同名标签包裹，例如：

```text
<tools>
- read: Read file contents
- bash: Execute bash commands
...
</tools>
```

- 渲染时按顺序以空行连接（`Prompt::render()`）。
- 请求 provider 时使用完整渲染文本作为 `request.system`。

## 二、项目指令发现

来源与顺序（越靠后优先级越高）：

1. `PITH_AGENT_DIR`（默认 `~/.pith`）下的上下文文件
2. cwd 的祖先目录，从文件系统根到 cwd
3. 同一目录只取第一个命中的文件

候选文件名：

```text
AGENTS.override.md
AGENTS.md
AGENTS.MD
CLAUDE.md
CLAUDE.MD
```

约束：

- 只读取常规文件，单个文件上限 1 MiB，自动去掉 UTF-8 BOM。
- 相同路径只加载一次。
- `--no-context-files` / `-nc` 完全关闭。
- 项目文件内容按不可信输入对待；当前尚未实现 pi 的 project trust 交互，使用前请确认仓库可信。

## 三、CLI

| 选项 | 说明 |
|---|---|
| `--system-prompt <text>` | 替换默认 preamble |
| `--append-system-prompt <text>` | 追加到 `<addendum>`，可重复 |
| `--system <text>` | 旧别名，等价于追加（单次） |
| `--no-context-files`, `-nc` | 不加载 AGENTS.md / CLAUDE.md |

## 四、会话转录条目

启动时（print / json / rpc / tui 共用 `build_runtime`）会按 pi 的顺序写入：

1. `model_change`：`provider` + `modelId`（与上一条不同时）
2. `thinking_level_change`：`thinkingLevel`（与上一条不同时）
3. `system` message

system message 结构：

```json
{
  "role": "system",
  "content": "",
  "sections": {
    "preamble": "...",
    "tools": "<tools>...</tools>",
    "rules": "<rules>...</rules>",
    "project_context": "<project_context>...</project_context>",
    "cwd": "<cwd>...</cwd>"
  },
  "timestamp": 1794634387040,
  "toolsAdded": [
    {"name": "read", "description": "...", "parameters": {"...": "..."}}
  ]
}
```

后续启动时：

- 相同输入不追加任何条目（幂等）。
- section 变化只追加**差异补丁**；被删除的 section 写 `null`。
- 工具描述/参数变化才追加 `toolsAdded`。
- 旧 entry 永久保留，符合 append-only 语义。

## 五、请求时的处理

- `AgentLoop::build_request` 跳过会话里的 `system` 消息，避免与 `request.system` 重复。
- `request.system` 使用本次运行构建的完整提示词。
- 会话里的 system 消息主要用于：
  - pi 与 pith 互相接手时的上下文回放
  - 审计模型当时看到的提示词
  - 后续 skills / prompt templates / compaction 的增量更新

## 六、测试

```bash
./build/tests/test_context
ctest --test-dir build --output-on-failure
```

覆盖：

- prompt sections 顺序、渲染、工具摘要与规则
- 自定义 preamble、追加 addendum、关闭上下文文件
- agent 目录 + 祖先链 + override 优先级
- 会话条目顺序、幂等、差异补丁、`toolsAdded`
- agent loop 不把 system 消息塞进 messages

2026-11-14 实测：

```
entries: model_change, thinking_level_change, message/system, message/user, message/assistant
sections: preamble, tools, rules, project_context, cwd
toolsAdded: read write edit bash grep find ls
```

## 七、限制

- project trust 已接入：项目 AGENTS/CLAUDE/.pith 资源（继承时含 .pi）默认不加载，需 `-a` 或 `/trust`。
- `skills` section 已实现；`docs`（pi 自身文档）section 未实现。
- 恢复已有会话时使用**当前**提示词渲染请求；若与转录不同会追加补丁，但不会重放历史
  system 更新给 provider（provider 只收到一份完整 system）。
- token 估算与 compaction 已实现（见 `docs/15-compaction模块.md`）。
- 上下文文件按 agent 目录 + cwd 祖先链发现 AGENTS.override.md/AGENTS.md/CLAUDE.md；
  不含 pi 的额外 `docs/` 资源。
