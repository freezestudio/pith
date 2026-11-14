# theme：TUI 主题

> 语义颜色角色 + ANSI 映射。内置 dark/light，支持 JSON 主题文件；
> `NO_COLOR` 会关闭所有颜色。

## 一、来源与优先级

1. `--theme <file|dir>`（可重复）
2. `--use-theme <name>`
3. `settings.json` 的 `"theme"`
4. 内置 `dark`

主题目录：

- `~/.pi/agent/themes/*.json`
- `<cwd>/.pi/themes/*.json`（需要项目 trust）

`--no-themes` 关闭目录发现，但显式 `--theme` 仍会加载。

## 二、主题格式

```json
{
  "name": "my-theme",
  "extends": "dark",
  "colors": {
    "text": "default",
    "dim": "brightBlack",
    "accent": "cyan",
    "success": "green",
    "warning": "yellow",
    "error": "red",
    "code": "magenta",
    "border": "brightBlack",
    "user": "cyan",
    "assistant": "default",
    "tool": "magenta",
    "status": "brightBlack"
  },
  "boldHeadings": true
}
```

- `extends` 只支持内置 `dark` / `light`。
- 颜色名：`default`、`black`…`white`、`brightBlack`…`brightWhite`、
  `gray/grey`；也可直接写 ANSI 转义序列（以 ESC 开头）。
- 未知字段忽略。

## 三、CLI

```bash
pith --tui-mode fullscreen --use-theme light
pith --theme ~/my-theme.json
pith --theme ~/themes --use-theme my-theme
```

## 四、实现

- `Theme` 保存语义角色的 ANSI 序列；App/Markdown 通过 `theme_.color(role)` 取值。
- `NO_COLOR` 下仍保留主题选择，但所有 `paint` 返回原文。
- 项目主题受 trust 门控；未信任时回退到全局/内置主题。

## 五、限制

- 只支持 16 色名称；不解析 256/truecolor 主题文件（可直接写原始 ANSI 实现 truecolor）。
- 没有主题预览 UI 或交互式切换；重启生效。
- keybindings 主题/配置未实现。
