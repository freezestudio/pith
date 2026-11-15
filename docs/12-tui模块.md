# tui：main-screen 交互界面

> 不使用 alt-screen：对话与工具输出按行追加到终端 scrollback，底部是接近原生 pi
> regular 模式的输入区与状态栏。目标是小而稳的 REPL，而不是完整复刻 pi 的组件树。

## 一、启动

```bash
# 显式进入
pith --mode tui
pith --mode tui --tui-mode fullscreen
pith --mode tui --session <已有会话路径或 ID> --cwd ./repo

# stdin/stdout 都是 TTY 时默认进入；带 prompt 作为初始消息
pith
pith -c
pith "总结这个项目的结构"

# 带初始文件/消息进入（同原生 pi）
pith @README.md "总结这个项目"
```

- 复用 print/json/rpc 的装配：provider、工具、会话、系统提示完全一致。
- stdin 或 stdout 不是 TTY 时拒绝启动（退出码 2），避免把 ANSI 写入管道。

## 二、界面

```text
 pith 0.1.0  ·  deepseek/deepseek-flash  ·  /path/to/repo
 Ctrl-C 中止  ·  Ctrl-D 退出  ·  / 命令  ·  @ 文件  ·  ! bash

[Context]
  ~/.pi/agent/AGENTS.md
[Prompts]
  /build, /code-reviewer, /plan

────────────────────────────────────────────────────────────
 用 bash 执行 pwd
────────────────────────────────────────────────────────────
 → /model  <provider/model> — Select model
   /thinking  <off|minimal|low|medium|high|xhigh|max> — Set thinking level
  (1/21)
/path/to/repo
↑2.3k ↓45 R3.1k CH57.4% $0.000 57.0%/1M (auto)   (deepseek) deepseek-flash • high
```

- 启动时列出已加载的 Context / Skills / Prompts（含 MCP prompts）/ MCP 工具数。
- regular 模式：输入区上下分隔线，输出追加到终端 scrollback。
- fullscreen 模式（`--tui-mode fullscreen` 或 `settings.tuiMode`）：alt-screen +
  固定底部 footer，transcript 在可视区域内滚动；`PgUp`/`PgDn` 翻阅历史。
  fullscreen 启用 SGR 鼠标（`?1000h`/`?1006h`）：滚轮滚动、点击选择器条目
  与点击内容区回到最新；退出时关闭鼠标并恢复 alt-screen。
- 状态栏：累计 input/output/cacheRead/cacheWrite token、最近一次请求的 cache 命中率
  （`CHxx.x%`）、目录价成本（`$x.xxx`）、上下文占用比例/窗口、自动压缩、
  provider / model / thinking；`workspace` 沙箱时右侧追加 `• workspace`。成本来自
  `usage.cost.total`，包含 compaction / warm usage。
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
- `Enter`：
  - 命令条目：应用并立即执行（与原生 pi 一致）。
  - 文件/目录条目：先应用补全，再按一次 Enter 提交。
- 文件索引在首次输入 `@` 时构建，跳过 `.git`、`node_modules`、`build*`、
  `CMakeFiles` 等目录。

### 运行中 steering

agent 运行期间输入区仍然可编辑（regular 模式会临时接管底部 footer，输入前缀变为 `↳`）：

- `Enter` 把当前输入作为 steering 发送；输入清空并回显一行 `↳ queued: …`。
- steering 在下一个轮次边界被消费：工具批之间、或本轮 assistant 结束后。
- 已经派发的工具不会被打断；需要立即停止请用 `Ctrl-C` / `Esc`。
- 恰好在本轮收尾时到达的 steering 会自动再跑一轮，不会静默留在队列里。
- `!bash` 与 `/tree` 分支切换运行中不可 steering，按键会被忽略。
- 运行中输入同样支持 `Tab` 补全（`/` 命令、MCP prompts、`@` 文件）与 `↑`/`↓` 历史；
  补全打开时 `Enter` 先应用补全，`Esc` 先关闭补全而不是中止任务。
- fullscreen 模式下输入行始终可见；regular 模式在开始输入后才显示底部输入区。

## 四、按键

| 按键 | 行为 |
|---|---|
| `Enter` | 空闲：提交；运行中：把输入作为 steering 发送给 agent |
| `Ctrl-C` | 空闲：清空输入；运行中：中止当前轮（steering 已排队时同样中止） |
| `Ctrl-D` | 空输入时退出；否则删除光标处字符 |
| `←` / `→` | 左右移动（UTF-8 安全） |
| `Ctrl-B` / `Ctrl-F` | 同左/右；输入为空时 `Ctrl-F` 打开 transcript 搜索 |
| `Home` / `End`、`Ctrl-A` / `Ctrl-E` | 行首/行尾 |
| `Backspace` / `Delete` | 删除前/后一个码点 |
| `Ctrl-K` / `Ctrl-U` | 删到行尾/行首 |
| `Ctrl-W` | 删除前一个词 |
| `↑` / `↓`、`Ctrl-N` | 无补全菜单时浏览历史 |
| `Ctrl-P` | 循环切换模型（`--models` 限定集合） |
| `Ctrl-G` | 用 `$VISUAL`/`$EDITOR` 编辑当前输入 |
| `Ctrl-X` | 复制上一条 assistant 文本到剪贴板（失败时 OSC 52） |
| `Ctrl-O` | 展开/折叠最后一条工具输出（fullscreen 可折叠；regular 仅追加） |
| `/search [query]` | fullscreen transcript 搜索；↑/↓ 或 Enter 跳转，Esc 关闭 |
| `/image <path>` | 附加图片到下一轮（视觉模型） |
| `Tab` / `Esc` | 应用补全 / 关闭补全 |
| `PgUp` / `PgDn` | fullscreen 模式翻阅 transcript |
| 滚轮 / 点击 | fullscreen 模式：滚轮翻阅；点击选择器条目选中并在释放时激活；点击内容区回到最新 |
| 粘贴 | 支持 bracketed paste；换行折叠为空格 |
| `!<cmd>` | 直接执行 bash，不进入 agent |
| `/compact [instructions]` | 手动压缩上下文 |
| `/session` | 查看消息数、上下文占用与自动压缩状态 |
| `/thinking <level>` | 切换 off/minimal/low/medium/high/xhigh/max |
| `/trust` | 保存当前项目的 trust 决策；重启后加载项目资源 |
| `/image <path>` | 附加图片（png/jpeg/gif/webp）到下一条消息 |
| `/tools` | 列出当前启用的工具 |
| `/hotkeys` | 显示快捷键 |
| `/model` | 打开模型选择器（↑/↓ 选择，Enter 切换，Esc 取消） |
| `/model <pattern>` | 直接热切换模型（provider/id 或模糊匹配） |
| `/tree` | 会话树选择器：Enter 切换并生成分支摘要，Tab 直接切换，Esc 取消 |
| `/resume` | 打开会话选择器（↑/↓ 选择，Enter 切换；恢复该会话的模型与 thinking） |
| `/new` | 新建会话（保留当前模型与 thinking） |
| `/fork` / `/clone` | 复制当前会话并切换（保留模型与 thinking） |
| `/name [name]` | 查看或设置会话名；`/name ` 清空 |
| `/sessions` | 列出当前目录最近会话（只读） |
| `/export [path]` | 导出会话：默认 HTML；`.jsonl` 后缀复制原始会话；支持引号路径 |

### 自定义键位

来源与优先级（后者覆盖前者）：

1. 内置默认绑定
2. `~/.pi/agent/keybindings.json`
3. `<cwd>/.pi/keybindings.json`（需要项目 trust）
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

- `app.clear`、`app.exit`、`app.interrupt`、`app.model.cycleForward`、
  `app.editor.external`、`app.message.copy`
- `tui.editor.*`：cursorUp/Down/Left/Right、cursorLineStart/End、
  deleteCharBackward/Forward、deleteWordBackward、deleteToLineStart/End、
  historyPrevious/Next、pageUp/pageDown
- `tui.input.submit`、`tui.input.tab`
- `tui.select.up/down/confirm/cancel`

按键写法：`ctrl+<a-z>` 与命名键 `enter`/`escape`/`tab`/`backspace`/
`delete`/`up`/`down`/`left`/`right`/`home`/`end`/`pageup`/`pagedown`
（`pgup`/`pgdn` 等别名可用）。

限制：

- 暂不支持 `alt+`、`shift+` 组合；遇到会打印警告并忽略该项。
- 普通可打印字符不能作为绑定（避免与输入冲突）。
- 未知 action、非法值会警告并保留原绑定。

输入框按显示宽度水平滚动，CJK/emoji 不会被截断或错位。

## 五、实现结构

```text
src/tui/
├── terminal.{hpp,cpp}     termios 原始模式 RAII、TIOCGWINSZ
├── key_parser.{hpp,cpp}   字节流 → 按键（CSI、bracketed paste、UTF-8 分片）
├── line_editor.{hpp,cpp}  纯逻辑单行编辑器 + 历史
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
热切换、bash/read 工具渲染、Ctrl-C 中止、状态栏 token 统计均正常。

2026-11-15 实测（本地假 OpenAI SSE 服务 + tmux，regular/fullscreen 各一次）：
流式输出中键入 steering 并回车，second request 的 messages 含该文本，队列回显与
`STEER-ACK` 正常，token/cost 统计更新；运行中用 `Tab` 补全 `/mcp__fake__greet` 并
发送，second request 含 MCP prompt 展开后的文本。

2026-11-15 实测（同一 pty 环境）：fullscreen `Ctrl-F`/`/search` 打开搜索、
结果跳转与 Esc 关闭；单按 Esc 在 50ms 超时后生效；bash 工具流式输出逐行出现且不重复；
edit 成功显示 `@@`/`-`/`+` diff；settings `permissions.tools.bash=ask` 时
footer 出现确认提示，`y` 后执行、`n`/`Esc` 拒绝；RPC `permission_request` +
`permission_response` 同样通过。

## 九、限制

- regular 模式运行中默认不保持 footer；开始输入 steering 后临时显示并持续重绘。
  fullscreen 模式底部 footer 固定。
- regular 模式终端 resize 后旧输入区可能留下少量分隔线残影；fullscreen 无此问题。
- 没有图片预览、多行编辑与 LaTeX；transcript 搜索仅支持 fullscreen（regular 用终端回滚搜索）。
- 运行中 steering 只支持单行文本；图片附件与内置斜杠命令（`/model` 等）需等本轮结束。
  运行中按 `/` 只会作为普通文本或 prompt 模板展开，不会执行内置命令。
- 不支持多行编辑；粘贴内容折叠为单行。
- 不做完整 Markdown（表格合并单元格、脚注、LaTeX 等仍不支持）。
- 斜杠命令：`/exit`、`/model`（选择器）、`/thinking`、`/compact`、`/session`、
  `/tools`、`/image`、`/trust`、`/resume`、`/new`、`/fork`、`/name`、`/tree`、
  `/search`、`/hotkeys`，以及 skills、prompt templates 与 MCP prompts。
- 会话可通过 `/resume`、`/new`、`/fork`/`/clone`（或启动时 `-r`）切换；
  `/tree` 支持分支切换并生成 branch summary。
- 暂不支持 Windows ConPTY；目标平台为 Linux/macOS 终端与 tmux。
