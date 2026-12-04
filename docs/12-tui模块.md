# tui：main-screen 交互界面

> 默认 fullscreen（alt-screen + 固定底部输入区），与原生 pi 一致；`--tui-mode regular`
> 保留终端 scrollback 的 main-screen 模式。目标是接近原生 pi 的日常手感，
> 而不是完整复刻 pi 的组件树。

## 一、启动

```bash
# 显式进入
pith --mode tui
pith --mode tui --tui-mode regular
pith --mode tui --session <已有会话路径或 ID> --cwd ./repo

# stdin/stdout 都是 TTY 时默认进入；带 prompt 作为初始消息
pith
pith -c
pith "总结这个项目的结构"

# 带初始文件/消息进入（同原生 pi）
pith @README.md "总结这个项目"
```

- 默认 `--tui-mode fullscreen`；`settings.tuiMode` 或显式参数可切回 `regular`。
- 启动时启用 bracketed paste，并协商 Kitty keyboard protocol /
  xterm modifyOtherKeys；不支持扩展键的终端回退到 `Ctrl-J` 换行。
- 复用 print/json/rpc 的装配：provider、工具、会话、系统提示完全一致。
- 首次遇到项目 `.pith` 资源时，footer 显示 `⚠ 项目本地资源未信任 [y/N]`：
  - `y` 写入 trust.json，提示重启后加载；
  - `n`/`Esc` 写入拒绝，后续不再询问。
- stdin 或 stdout 不是 TTY 时拒绝启动（退出码 2），避免把 ANSI 写入管道。

## 二、界面

```text
 ▀▀█ ▄█▄█▄▄  v0.1.11  ·  deepseek/deepseek-flash  ·  /path/to/repo
 █▀ █ █▄█ █  Esc 中止  ·  Ctrl-C 清空  ·  Ctrl-D 退出  ·  / 命令  ·  @ 文件  ·  ! bash

[Context]
  ~/.pith/AGENTS.md
[Prompts]
  /build, /code-reviewer, /plan

────────────────────────────────────────────────────────────
 用 bash 执行 pwd
────────────────────────────────────────────────────────────
 → /model  <provider/model> — Select model
   /thinking  <off|minimal|low|medium|high|xhigh|max> — Set thinking level
  (1/21)
/path/to/repo
↑2.3k ↓45 R3.1k CH57.4% $0.000 57.0%/1M (auto)   (deepseek) deepseek-flash • high • main
```

- 启动时列出已加载的 Context / Skills / Prompts（含 MCP prompts）/ MCP 工具数。
- regular 模式：输入区上下分隔线，输出追加到终端 scrollback。
- fullscreen 模式（默认；`--tui-mode regular` 可关闭）：alt-screen +
  固定底部 footer，transcript 在可视区域内滚动；`PgUp`/`PgDn` 翻阅历史。
  fullscreen 启用 SGR 鼠标（`?1000h`/`?1006h`）：滚轮滚动、点击选择器条目
  与点击内容区回到最新；退出时关闭鼠标并恢复 alt-screen。
- 状态栏：累计 input/output/cacheRead/cacheWrite token、最近一次请求的 cache 命中率
  （`CHxx.x%`）、目录价成本（`$x.xxx`）、上下文占用比例/窗口、自动压缩、
  provider / model / thinking / git 分支；`workspace` 沙箱时右侧追加
  `• workspace`。上下文占用 ≥50% 用 warning 色、≥75% 用 error 色。
  分支在启动时从 `.git/HEAD` 读取（支持 worktree 的 `.git` 文件，detached
  显示 7 位短 hash）。成本来自 `usage.cost.total`，包含 compaction / warm usage。
- 用户输入以单空格缩进回显；assistant 文本与 thinking 同样缩进（thinking 为暗色）。
- 工具调用采用原生 pi 风格：

```text
 $ pwd
 /path/to/repo
 Took 0.0s

 read /etc/hostname
 ENOENT: no such file or directory

 edit src/main.cpp
 Successfully replaced 1 block(s)
```

- 不再输出 `⏺` / `⎿` / JSON 参数；bash 显示 `$ 命令` 与耗时，read/edit/write 显示路径。
- bash 等支持流式输出的工具会实时追加输出（上限约 200 行/64 KiB，超出提示截断）。
- edit 成功时渲染 unified diff：`+` 绿色、`-` 红色、`@@` 强调色，最多 12 行预览。
- 权限策略要求确认时，footer 显示 `⚠ <tool>: <detail> [reason] y/N`；`y` 允许、
  `n`/`Esc` 拒绝、`Ctrl-C` 拒绝并中止。
- 工具结果最多显示 6 行、每行 200 字符；完整内容仍在会话文件里。
- 一轮正常结束后不再打印 `✓ 完成`；中止与错误分别显示 `■ Interrupted` / `✗ <错误>`。
- 运行中在输出前显示 `⠋ Working`，首个 token/工具事件到达后清除。

## 三、补全菜单

输入 `/` 或 `@` 会打开补全菜单，条目显示在输入框下方：

```text
 /mo
────────────────────────────────────────
 → /model  <provider/model> — Select model
   /web-performance-auditor  Web performance engineer …
  (1/2)
```

- `/`：内置命令、prompt templates、skills（`/skill:name`）、MCP prompts
  （`/mcp__server__prompt`）与 JSON 扩展命令。
- `@`：当前 cwd 的文件与目录；目录带 `/`，再次补全进入下一级。
- `↑` / `↓` 移动选择，`Tab` 应用，`Esc` 关闭。
- 输入区支持多行（`Ctrl-J` 换行）；终端启用 bracketed paste 后，整段粘贴保留
  换行并以最多 8 行的窗口显示，超出部分在输入区内滚动。
- `Enter`：
  - 命令条目：应用并立即执行（与原生 pi 一致）。
  - 文件/目录条目：先应用补全，再按一次 Enter 提交。
- 文件索引在首次输入 `@` 时构建，跳过 `.git`、`node_modules`、`build*`、
  `CMakeFiles` 等目录。

### 运行中 steering

agent 运行期间输入区仍然可编辑（regular 模式会临时接管底部 footer，输入前缀变为 `↳`）：

- `Enter` 把当前输入作为 steering 发送；输入清空并回显一行 `↳ queued: …`。
- `Alt-Enter` 把输入队列为 follow-up（本轮自然结束后执行），回显 `↳ queued follow-up`。
- `Alt-Up` 把尚未消费的 steer/follow-up 全部取回编辑器。
- steering 在下一个轮次边界被消费：工具批之间、或本轮 assistant 结束后。
- 已经派发的工具不会被打断；需要立即停止请用 `Esc`（会中止并把队列恢复到编辑器）。
  `Ctrl-C` 只清空输入，不中止任务。
- 恰好在本轮收尾时到达的 steering 会自动再跑一轮，不会静默留在队列里。
- `!bash` 与 `/tree` 分支切换运行中不可 steering，按键会被忽略。
- `!cmd` 作为 `bashExecution` 进入模型上下文；`!!cmd` 只写入会话历史
  （`excludeFromContext`），不进入上下文。
- `!cmd`/`!!cmd` 与 agent 内 bash 工具使用同一套 workspace 沙箱配置；
  `--sandbox workspace` 下写工作区外文件同样会被内核沙箱拒绝。
- 运行中输入同样支持 `Tab` 补全（`/` 命令、MCP prompts、`@` 文件）与 `↑`/`↓` 历史；
  补全打开时 `Enter` 先应用补全，`Esc` 先关闭补全而不是中止任务。
- fullscreen 模式下输入行始终可见；regular 模式在开始输入后才显示底部输入区。

## 四、按键

| 按键 | 行为 |
|---|---|
| `Enter` | 空闲：提交；运行中：把输入作为 steering 发送给 agent |
| `Ctrl-J` / `Shift-Enter` | 插入换行（多行输入；Shift-Enter 需终端支持扩展键） |
| `Alt-Enter` | 空闲：同 Enter；运行中：队列为 follow-up（本轮结束后执行） |
| `Alt-Up` | 把所有 steer/follow-up 排队消息取回编辑器 |
| `Esc` | 运行中：中止当前轮并把排队消息恢复到编辑器；空闲：清补全，空输入连按两次打开会话树 |
| `Ctrl-C` | 清空输入；500ms 内连按两次退出（运行中不中止任务） |
| `Ctrl-D` | 空输入时退出；否则删除光标处字符 |
| `Ctrl-Z` | 挂起到后台（交互式 shell 下可用 `fg` 恢复） |
| `←` / `→` | 左右移动（UTF-8 安全） |
| `Ctrl-←` / `Ctrl-→`、`Alt-←` / `Alt-→`、`Alt-B` / `Alt-F` | 按词移动 |
| `Alt-Backspace` | 删除前一个词 |
| `Ctrl-B` / `Ctrl-F` | 同左/右；输入为空时 `Ctrl-F` 打开 transcript 搜索 |
| `Home` / `End`、`Ctrl-A` / `Ctrl-E` | 当前行行首/行尾 |
| `Backspace` / `Delete` | 删除前/后一个码点（可跨行合并） |
| `Ctrl-K` / `Ctrl-U` | 删到当前行行尾/行首（写入 kill ring） |
| `Ctrl-W` | 删除前一个词（写入 kill ring） |
| `Alt-D` | 删除下一个词（写入 kill ring） |
| `Ctrl-Y` | 粘贴最近一次 kill 的文本 |
| `Alt-Y` | yank-pop：切换到更早的 kill 内容 |
| `Ctrl--` / `Ctrl-_` | 撤销上一次编辑（连续输入/退格合并为一步） |
| `↑` / `↓`、`Ctrl-N` | 多行输入时先移动光标行，到首/末行再浏览历史 |
| `Ctrl-P` / `Ctrl-Shift-P` | 正向/反向循环切换模型（`--models` 限定集合） |
| `Ctrl-L` | 打开模型选择器 |
| `Shift-Tab` | 循环 thinking 级别 |
| `Ctrl-T` | 隐藏/显示后续 thinking 输出（已输出的历史不回改） |
| `Ctrl-G` | 用 `$VISUAL`/`$EDITOR` 编辑当前输入（保留多行） |
| `Ctrl-X` | 复制上一条 assistant 文本到剪贴板（失败时 OSC 52） |
| `Ctrl-O` | fullscreen：全局展开/折叠所有已记录的工具输出；regular：切换后续输出展开/折叠（历史不可回改） |
| `/search [query]` | fullscreen transcript 搜索；↑/↓ 或 Enter 跳转，Esc 关闭 |
| `/image <path>` | 附加图片到下一轮（视觉模型） |
| `Tab` / `Esc` | 应用补全 / 关闭补全 |
| `PgUp` / `PgDn` | fullscreen 翻一页 |
| `Alt-PgUp` / `Alt-PgDn` | fullscreen 向上/向下滚动 3 行 |
| `Ctrl-Home` / `Ctrl-End` | fullscreen 跳到 transcript 顶部/底部 |
| `Ctrl-Shift-Up` / `Ctrl-Shift-Down` | 跳到上一条/下一条用户消息 |
| 滚轮 / 点击 | fullscreen 模式：滚轮翻阅；点击选择器条目激活；拖选 transcript 复制到剪贴板；单击工具块展开/折叠，空白处回到最新 |
| 粘贴 | bracketed paste 保留换行；`Ctrl-V` 优先附加剪贴板图片，否则插入文本 |
| 拖放图片 | 粘贴/拖放图片路径自动附加；非图片路径按普通文本处理 |
| `!<cmd>` | 直接执行 bash，不进入 agent |
| `/compact [instructions]` | 手动压缩上下文 |
| `/session` | 查看消息数、上下文占用与自动压缩状态 |
| `/thinking <level>` | 切换 off/minimal/low/medium/high/xhigh/max |
| `/trust` | 保存当前项目的 trust 决策；重启后加载项目资源 |
| `/image <path>` | 附加图片（png/jpeg/gif/webp）到下一条消息 |
| `/settings` | 交互式设置：thinking 级别/显隐、steering/follow-up 模式、TUI 模式；即时写入 settings.json |
| `/tools` | 列出当前启用的工具 |
| `/hotkeys` | 显示快捷键 |
| `/model` | 打开模型选择器（输入即过滤，↑/↓ 选择，Enter 切换，Esc 取消） |
| `/model <pattern>` | 直接热切换模型（provider/id 或模糊匹配） |
| `/tree` | 会话树选择器：输入过滤；Ctrl-←/→ 折叠/展开；Ctrl-D/T/U/L/A 过滤（全部/无工具/仅用户/仅标签）；Alt-L 编辑标签；Alt-T 标签时间戳；Enter 切换并总结，Tab 直接切换，Esc 取消 |
| `/resume` | 会话选择器：输入过滤（名称/路径）；Ctrl-R 重命名、Ctrl-D 删除（两次确认）、Ctrl-S 排序、Ctrl-P 显示路径；Enter 切换 |
| `/import <file.jsonl>` | 导入 JSONL 会话（保留 ID/cwd），复制到当前会话目录并切换 |
| `/copy` | 复制最后一条 assistant 文本（同 `Ctrl-X`） |
| `/login [provider]` | 选择 provider 并输入 API key，写入 auth.json；github-copilot 提示用 CLI 设备码 |
| `/logout [provider]` | 移除 provider 凭据（默认当前模型 provider） |
| `/bug [description]` | 在 cwd 生成本地诊断 Markdown（版本/模型/会话/工具列表） |
| `/share` | 导出 HTML；有 `gh` 时创建 GitHub gist，否则给出本地路径 |
| `/changelog` | 显示内置的 0.1.0 功能摘要 |
| `/scoped-models` | 选择 Ctrl+P 循环集合：Space/Enter 切换、Ctrl-A 全选、Ctrl-X 全不选、Ctrl-S 保存 |
| `/reload` | 重建 TUI 运行时：重读 settings/模型/keybindings/主题/技能与上下文，保留当前会话 |
| `/new` | 新建会话（保留当前模型与 thinking） |
| `/fork` / `/clone` | 复制当前会话并切换（保留模型与 thinking） |
| `/name [name]` | 查看或设置会话名；`/name ` 清空 |
| `/sessions` | 列出当前目录最近会话（只读） |
| `/export [path]` | 导出会话：默认 HTML；`.jsonl` 后缀复制原始会话；支持引号路径 |

### 设置菜单

`/settings` 打开交互式设置：`↑/↓` 选择，`←/→` 修改，`Esc` 关闭。当前覆盖：

- Thinking level（off/minimal/low/medium/high/xhigh/max）
- Thinking output（visible/hidden，隐藏后续 thinking）
- Inline images（visible/hidden，regular 终端内联预览）
- Auto compaction（on/off）
- Steering mode / Follow-up mode（one-at-a-time/all）
- TUI mode（fullscreen/regular，写入后需重启生效）

修改会立即应用到当前会话，并原子写回 `<agent-dir>/settings.json`（保留其它字段）。

### 自定义键位

来源与优先级（后者覆盖前者）：

1. 内置默认绑定
2. `~/.pith/keybindings.json`
3. `<cwd>/.pith/keybindings.json`（需要项目 trust）
4. `--keybindings <path>`（可重复）

`--no-keybindings` 关闭文件发现，保留内置默认。格式为 pi 风格的
action → 字符串或数组：

```json
{
  "app.model.cycleForward": "ctrl+y",
  "tui.input.submit": ["enter"],
  "tui.select.cancel": ["escape", "ctrl+c"]
}
```

支持的 action：

- `app.clear`、`app.exit`、`app.interrupt`、`app.model.cycleForward/Backward`、
  `app.model.select`、`app.thinking.cycle`、`app.thinking.toggle`、`app.suspend`、
  `app.message.followUp`、`app.message.dequeue`、`app.editor.external`、
  `app.message.copy`、`app.tools.expand`、`app.clipboard.pasteImage`
- `tui.editor.*`：cursorUp/Down/Left/Right、cursorWordLeft/Right、cursorLineStart/End、
  deleteCharBackward/Forward、deleteWordBackward、deleteToLineStart/End、
  historyPrevious/Next、pageUp/pageDown、undo、yank、yankPop
- `tui.input.submit`、`tui.input.tab`、`tui.input.newLine`
- `tui.select.up/down/confirm/cancel`
- `tui.altScreen.top/bottom/lineUp/lineDown/previousPrompt/nextPrompt`

按键写法支持多修饰键：`ctrl+`、`alt+`（`option+`）、`shift+`、`meta+`
（`super+`/`cmd+`），最后一段为单字符或命名键
`enter`/`escape`/`tab`/`backspace`/`delete`/`up`/`down`/`left`/`right`/`home`/`end`/
`pageup`/`pagedown`（`pgup`/`pgdn` 等别名可用）。例如：

```json
{
  "app.model.cycleBackward": "ctrl+shift+p",
  "tui.input.newLine": ["shift+enter", "ctrl+j"],
  "app.message.followUp": "alt+enter",
  "tui.editor.cursorWordLeft": ["alt+left", "alt+b"]
}
```

限制：

- 无修饰的普通可打印字符不能作为绑定（避免与输入冲突）；加 `ctrl/alt/shift/meta`
  后可以绑定字符。
- 终端本身不支持扩展键时，`shift+enter`、`ctrl+shift+p` 等组合可能无法送达；
  `ctrl+j` 始终可用。
- 未知 action、非法值会警告并保留原绑定。

输入框按显示宽度水平滚动，CJK/emoji 不会被截断或错位。

## 五、实现结构

```text
src/tui/
├── terminal.{hpp,cpp}     termios 原始模式 RAII、TIOCGWINSZ
├── key_parser.{hpp,cpp}   字节流 → 按键（CSI、bracketed paste、UTF-8 分片）
├── line_editor.{hpp,cpp}  纯逻辑多行编辑器（光标行列、历史）
├── completion.{hpp,cpp}   `/` 命令与 `@` 文件补全（纯逻辑，可单测）
├── format.{hpp,cpp}       状态栏、工具标题、diff 预览（纯逻辑，可单测）
├── component.hpp          最小组件树（Text/Spacer/Stack，footer 与 overlay 复用）
├── search.{hpp,cpp}       transcript 搜索、ANSI strip/高亮（纯逻辑，可单测）
├── app.{hpp,cpp}          main-screen 渲染、线程、信号、输入循环
└── run.cpp                模式入口
```

- **主线程**：`poll` stdin 与自建唤醒管道；处理按键、重绘底部输入区、响应 SIGWINCH。
- **工作线程**：跑 `AgentLoop::run` 或 `!bash`，事件直接渲染到 stdout；结束时唤醒主线程。
- 所有终端写操作共用一把 `io_` 锁，避免流式文本与输入区重绘交错。
- 底部输入区是“多行粘性区域”：输出前上移清空，输出后重绘；不使用 alt-screen。
- SIGWINCH/SIGTERM/SIGHUP 通过自管道唤醒，信号处理函数只做 `write` 与原子标记。
- 退出时中止在跑任务、join 工作线程、清空输入区、恢复 termios。

## 六、组件树与搜索

footer 由 `StackComponent` 组合 `TextComponent`（分隔线、输入/搜索行、补全/选择器、
权限提示、cwd、状态栏）生成；overlay 与权限提示走同一棵树。transcript 仍是逐行
scrollback，组件树不接管历史输出。

fullscreen 搜索：

- `Ctrl-F`（输入为空）或 `/search [query]` 打开；query 支持 UTF-8、退格、Ctrl-U。
- 结果按行匹配，显示行号与去 ANSI 的预览；↑/↓ 或 Enter 循环选择。
- 选中项会滚动到视口中央并用 reverse video 高亮；Esc 关闭。
- 搜索索引在每次 query 变化时重建（`fullscreen_lines_` 变化后重新搜索即可）。
- regular 模式不支持（终端自身回滚搜索更合适）。

## 七、渲染策略

- 流式文本按行做轻量 Markdown 渲染：标题、列表（含嵌套缩进）、引用、围栏代码、
  粗体、行内代码、删除线、链接、pipe 表格（宽度对齐、CJK 宽度、自动换行）。
- 表格会缓冲到空行或消息结束再排版；颜色通过主题角色获取（见 `docs/19-theme模块.md`）。
- 围栏代码按语言做基础语法着色（C/C++/Rust/Go/JS/TS/Python/Shell 等关键字、
  数字、字符串、注释）。
- 不完整行在消息结束/工具调用前 flush，避免丢字。
- thinking 增量按行缓冲后以暗色缩进输出（避免 steering 重绘截断半行）；
  thinking → text 切换时自动换行。
- 状态栏指标按会话累计 usage 与当前上下文估算更新；fullscreen 与运行中 steering
  输入区会实时重绘，regular 模式默认仍只在空闲时刷新。
- `NO_COLOR` 环境变量可关闭 ANSI 颜色。

## 八、测试

```bash
ctest --test-dir build --output-on-failure
./build/tests/test_tui
```

离线用例覆盖：ASCII/UTF-8 插入与退格、跨码点移动、词移动、删词、历史、CSI 按键
（含 PgUp/PgDn）、UTF-8 分片、bracketed paste、`set_text`、`/`/`@` 补全检测与过滤、
文件索引、状态栏（token/cache hit/成本/上下文）、diff 预览、组件树渲染、
transcript 搜索（ANSI strip、CJK 列、高亮）、工具标题与耗时、
Markdown（表格/嵌套列表/代码着色）。

真实终端冒烟（`tmux` / `script` 分配 pty）：

```bash
tmux new -d -s pith 'pith --mode tui --no-mcp'
tmux send-keys -t pi '用 bash 执行 pwd，只回复 OK' Enter
tmux capture-pane -p -t pi
```

2026-11-14 实测：`/` 菜单、`@src/` 文件补全、`!pwd`、`/thinking low`、`/model`
热切换、bash/read 工具渲染、Esc 中止、状态栏 token 统计均正常。

2026-11-15 实测（本地假 OpenAI SSE 服务 + tmux，regular/fullscreen 各一次）：
流式输出中键入 steering 并回车，second request 的 messages 含该文本，队列回显与
`STEER-ACK` 正常，token/cost 统计更新；运行中用 `Tab` 补全 `/mcp__fake__greet` 并
发送，second request 含 MCP prompt 展开后的文本。

2026-11-15 实测（同一 pty 环境）：fullscreen `Ctrl-F`/`/search` 打开搜索、
结果跳转与 Esc 关闭；单按 Esc 在 50ms 超时后生效；bash 工具流式输出逐行出现且不重复；
edit 成功显示 `@@`/`-`/`+` diff；settings `permissions.tools.bash=ask` 时
footer 出现确认提示，`y` 后执行、`n`/`Esc` 拒绝；RPC `permission_request` +
`permission_response` 同样通过。

2026-11-16 实测（tmux，regular）：bracketed paste 粘贴 3 行/13 行均保留换行，
输入区按 8 行窗口滚动；`Ctrl-J` 插入换行而非提交；`↑/↓` 在多行内
移动光标、到首/末行后翻历史；`Ctrl-U` 只删当前行；`Ctrl-G` 外部编辑器返回多行；
多行提交回显逐行缩进；运行中按 `Alt-Enter` 不会中止任务（后续接入 follow-up）。

2026-11-16 实测（按键协议/队列/默认模式）：默认启动为 fullscreen；`Shift-Tab`
循环 thinking；`Ctrl-L` 打开模型选择器；CSI-u `Shift-Enter` 插入换行；
`Alt-Enter` 在运行中排队 follow-up、`Alt-Up` 取回；`Esc` 中止并把队列恢复到
编辑器；运行中 `Ctrl-C` 只清空、不中止；空输入双击 `Esc` 打开会话树；
大粘贴显示 `[paste #1 +14 lines]` 占位符。

2026-11-16 实测（折叠/队列/导航）：fullscreen 连续两次 `read` 后 `Ctrl-O` 全局
展开与折叠两个工具块；`PgUp`/`Alt-PgUp`/`Ctrl-Home`/`Ctrl-End`/`Ctrl-Shift-Up/Down`
翻页、跳顶底与用户消息；`Ctrl--` 撤销连续输入、`Ctrl-Y` 恢复 kill 的文本；
状态栏显示 `↳N` 排队计数。

2026-11-16 实测（流式折叠/选择器/滚动条）：agent bash `seq 1 30` 结束后自动折叠为
6 行预览，`Ctrl-O` 全局展开/折叠；`/model` 输入 `gemini` 过滤；`/resume`、`/tree`
输入即过滤；长 transcript 右侧显示滚动条；`Alt-D` 删除下一个词并写入 kill ring。

2026-11-16 实测（设置/编辑）：`/settings` 切换 thinking high→xhigh、steering
one-at-a-time→all，状态栏与 settings.json 即时更新；`Alt-Y` 在两次 kill 后切换
yank 内容；保存设置保留原文件其它字段（单测覆盖）。

2026-11-16 实测（点击/剪贴板）：fullscreen 点击工具块只展开该块（再次点击折叠）；
`Ctrl-V` 在无图片时插入剪贴板文本，在有图片时附加图片并显示
`image attached from clipboard: image/png`。

2026-11-16 实测（会话/scoped-models）：`/resume` 重命名 demo、Ctrl-P 路径、
Ctrl-S 排序、Ctrl-D 两次删除非当前会话；`/scoped-models` 取消一个模型后保存，
settings.json 写入 `models` 数组，重启后选择器仍显示 3/4 启用。

2026-11-16 实测（reload/树折叠）：`/reload` 保留同一会话文件与模型/thinking，
重新读取 keybindings（改绑后 `Ctrl-Y` 立即生效）；`/tree` 对 root 按 `Ctrl-←`
折叠为一行、`Ctrl-→` 恢复完整子树。

2026-11-16 实测（拖放/树过滤）：粘贴 `/tmp/opencode/one.png` 自动附加图片；
`/tree` 按 `Ctrl-U` 只显示 user 条目并标记 `filter=user`。

2026-11-16 实测（鼠标选区）：fullscreen SGR 拖选后写入 `PITH_CLIPBOARD_CMD`，
显示 `✓ 已复制 N 字符`；Esc 可清除选区。

2026-11-16 实测（树标签）：`/tree` 选中 system 后 `Alt-L` 输入 `important`，
节点显示 `[important] system`，会话 JSONL 写入
`{"type":"label","targetId":"...","label":"important"}`（与 pi 格式一致）。

2026-11-16 实测（labeledOnly）：`Ctrl-L` 只显示带标签节点并标记 `filter=labeled`；
`Alt-T` 显示 `[important @2026-11-16T07:42:57.679Z]`。

2026-11-16 实测（导入）：`/import /tmp/opencode/import.jsonl` 复制到当前
sessions 目录并切换，显示 `Imported import.jsonl`。

2026-11-16 实测（regular 折叠）：`Ctrl-O` 后下一条 read 输出完整 30 行；再次
`Ctrl-O` 后下一条 read 恢复 6 行预览，历史输出保持不变。

2026-11-16 实现（内联图片）：Kitty/iTerm2 环境检测、分块序列与禁用开关通过单测；
regular 模式提交图片时插入预览序列，fullscreen 保持占位符。

2026-11-16 实测（auth）：`/login` 选择 deepseek 输入 `test-key-123`，auth.json 写入
`type=api_key`；`/logout deepseek` 后 auth.json 变为 `{}`。

2026-11-16 实测（bug/share）：`/bug test description` 生成
`pith-bug-<timestamp>.md`；`/share` 在无 `gh` 时导出
`/tmp/pith-share-<session>.html` 并提示本地路径。

2026-11-16 实现（changelog/LaTeX）：`/changelog` 输出 0.1.0 功能摘要；
Markdown 行内 `$x^2 + \\alpha$` 渲染为 `x² + α`，`\\frac{a}{b}` 渲染为 `a/b`。

2026-11-16 实测（settings 扩展）：`/settings` 切换 Inline images→hidden、
Auto compaction→off；settings.json 保留 models 并写入 `showImages=false`、
`compaction.enabled=false`，状态栏移除 `(auto)`。

2026-11-16 实现（mermaid）：`graph TD` / `A[Start] --> B[End]` 以块级树状图
输出 `[mermaid] graph TD`、`[Start]` 与 `└─ [End]`；单测覆盖。

2026-11-16 实现（fullscreen 图片）：Kitty `a=t` 传输 + `a=p` 放置 + 退出删除序列
通过单测；由 `PITH_FULLSCREEN_IMAGES=1` 显式启用，tmux 下跳过。2026-11-16 实测（trust）：带 `.pith/skills` 的 cwd 首次启动显示
`⚠ 项目本地资源未信任 [y/N]`；按 `n` 写入 trust.json `false`，重启后不再询问。

## 九、限制

- regular 模式运行中默认不保持 footer；开始输入 steering 后临时显示并持续重绘。
  fullscreen 模式底部 footer 固定。
- regular 模式终端 resize 后旧输入区可能留下少量分隔线残影；fullscreen 无此问题。
- 内联图片：regular 模式在 Kitty（PNG）或 iTerm2（PNG/JPEG/GIF/WebP）下可预览附件；
  `PITH_INLINE_IMAGES=0` 可关闭。fullscreen 在 Kitty 终端下可设
  `PITH_FULLSCREEN_IMAGES=1` 启用图片块（默认关闭，tmux 下跳过）。
- 行内 LaTeX 支持常见符号/上下标/`\frac`/`\sqrt` 的 Unicode 近似；mermaid
  `graph/flowchart` 以块级树状图渲染（`[A]` + `├─`/`└─`），复杂子图/样式仍简化。
- transcript 搜索仅支持 fullscreen（regular 用终端回滚搜索）。
- 运行中 steering 支持多行文本与粘贴；图片附件与内置斜杠命令（`/model` 等）需等本轮结束。
  运行中按 `/` 只会作为普通文本或 prompt 模板展开，不会执行内置命令。
- 输入区最多显示 8 行，超出在输入区内滚动；提交与外部编辑器保留完整多行文本。
- `Shift+Enter`、`Ctrl+Shift+P` 等组合依赖终端扩展键协议（已协商 Kitty /
  modifyOtherKeys）；tmux 需 `set -g extended-keys on`，否则可能退化为普通键。
  `Ctrl-J` 始终可用作换行回退。
- bracketed paste 需终端支持（现代终端与 tmux 均支持）；大段粘贴以
  `[paste #N +M lines]` 占位符显示，提交/外部编辑器时展开完整内容。
- `Ctrl-V` 读取剪贴板图片/文本（Linux：`wl-paste`/`xclip`，macOS：`pngpaste`）；
  可用 `PITH_CLIPBOARD_IMAGE_CMD` / `PITH_CLIPBOARD_TEXT_CMD` 覆盖读取命令。
- `Ctrl-T` 只隐藏后续 thinking 输出，已输出的历史不回改。
- `Ctrl-O` 在 fullscreen 下全局展开/折叠已记录的工具块（含流式 bash）；regular 模式
  切换后续工具输出的展开/折叠，已输出历史无法回改。
- fullscreen 内容超过视口时右侧显示滚动条；支持鼠标拖选复制与工具块点击。
- `/login` 在 TUI 内只保存 API key（明文输入、存入 auth.json）；github-copilot
  设备码 OAuth 请运行 `pith auth login github-copilot`。
- 不做完整 Markdown（表格合并单元格、脚注、LaTeX 等仍不支持）。
- 斜杠命令：`/exit`、`/model`（选择器）、`/thinking`、`/compact`、`/session`、
  `/tools`、`/settings`、`/scoped-models`、`/reload`、`/image`、`/trust`、`/resume`、`/import`、`/copy`、`/login`、`/logout`、`/bug`、`/share`、`/changelog`、`/new`、`/fork`、`/name`、`/tree`、
  `/search`、`/hotkeys`，以及 skills、prompt templates 与 MCP prompts。
- 会话可通过 `/resume`、`/new`、`/fork`/`/clone`（或启动时 `-r`）切换；
  `/tree` 支持分支切换并生成 branch summary。
- 暂不支持 Windows ConPTY；目标平台为 Linux/macOS 终端与 tmux。

### 终端状态与恢复（OSC 7501/7577）

- **OSC 7501 状态**：默认关闭；`PITH_PROGRAM_STATUS=1`（兼容
  `PI_PROGRAM_STATUS`）时向终端报告 `idle`/`working`/`blocked`/`done`/
  `error`。agent 运行与压缩为 `working`，插件 UI 等待为 `blocked`，
  取消回到 `idle`。不支持状态协议的终端会忽略这些序列。
- **OSC 7577 恢复**：仅当终端设置 `OSC7577_TOKEN` 时启用。TUI 启动与每轮
  agent 开始时报告恢复命令；新会话无消息时发送 `clear`；用户主动退出
  （Ctrl-D、`/exit`、Ctrl-C 两次）清除记录，SIGHUP/SIGTERM 等信号退出则
  保留记录供终端重启后恢复。
- 恢复命令包含 `--session <id|path>`、非默认的 `--agent-dir`/
  `--session-dir`，以及 `--tools`、`--no-extensions`、`--no-mcp`、
  `--models`、`--approve` 等限制/资源 flags；模型、thinking 与会话名由
  会话文件保存，不重复传递。命令超过协议 2048 字节上限时改为发送 `clear`。
- 子进程启动时经 `scrub_sensitive_env` 移除 `OSC7577_TOKEN`（变量名含
  `TOKEN`），避免 bash/MCP/插件注册自己的恢复命令。

### 渲染性能统计

设置 `PITH_TUI_STATS=1` 后：

- footer 的 cwd 行追加 `frame <最近一帧耗时>`。
- 退出时 stderr 输出 `pith tui stats: frames=... last=... avg=... max=... slow=...`。
- 整帧缓冲再一次写出，降低大帧的 syscall 次数。

用于定位大 transcript 的卡顿；默认关闭。
