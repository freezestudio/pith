# TUI 交互对齐评估与方案

> 历史文档（基线 `pith` @ `b0d85ad`）。当前 TUI 状态与最新差距以
> `docs/12-tui模块.md`、`docs/33-项目全景与风险评估.md` 为准；本文保留当时的
> 交互对齐方案用于追溯。
>
> 基线：本机 `pi 1.5.2`，源码 `~/github/agents/pi-dev` @ `22fc026b8`；本仓库
> `pith` @ `b0d85ad`。
> 评估范围：用户可见的 TUI 交互——按键、输入编辑、提交/队列、运行控制、补全与
> 选择器、输出折叠、状态栏、全屏导航、剪贴板/图片、设置与可发现性。
> 不评估 agent 内核、provider、会话格式和扩展运行时。

## 一、结论摘要

1. **主干已经对齐，差距集中在“手感”而非“功能有无”。** pith 已具备流式输出、
   `/`/`@` 补全、`!bash`、模型/thinking 切换、会话切换、工具折叠、全屏搜索、
   主题、键位配置、权限确认等，与 pi 的核心 REPL 体验接近。
2. **评估时的五个关键差距（其中输入链路已在 2026-11-16 修复）：**
   - **输入编辑**：多行编辑、`Ctrl+J` 换行、bracketed paste 已实现；剩余
     `Shift+Enter` 扩展键协议、大粘贴占位符、undo/kill ring。
   - **按键协议**：Kitty CSI-u / modifyOtherKeys 已接入，`Shift+Enter`、`Shift+Tab`、
     `Ctrl+Shift+P`、`Alt+方向` 等可解析；终端不支持时回退 `Ctrl+J`。
     `Alt+Enter` 已不会误触发中止，并接入 follow-up。
   - **运行中队列**：follow-up（`Alt+Enter`）、dequeue（`Alt+Up`）、`Esc` 恢复队列
     已实现；队列消费仍是一次取全部（pi 默认逐条）。
   - **输出控制**：thinking 可隐藏后续输出；`Ctrl+O` 在 fullscreen 下全局展开/折叠
     已记录的工具块（含流式 bash）。剩余：regular 回改、单条点击展开。
   - **默认模式与全屏交互不同**：默认已改为 fullscreen；fullscreen 仍缺少
     半页/单行/上一条用户消息/顶/底导航、滚动条、选择复制。
3. **推荐路线：不引入外部 TUI 框架，按 M8–M11 四阶段补齐。**
   先做“输入层（按键协议 + 多行 + 粘贴）+ 队列 + 输出折叠 + 默认模式”（约 7–10 人日），
   再做“状态栏 + 设置菜单 + 选择器 + 全屏导航”（约 8–12 人日），最后做“图片/视觉/长尾”
   （约 10–15 人日，可裁剪）。核心部分约 20 人日。
4. **应保留的差异：** regular 模式（保留终端原生 scrollback 与选择）、C++ 自绘主题、
   无 JS 扩展 UI。这些是架构选择，不应为了逐像素复刻 pi 而放弃。

## 二、基线与评估方法

- **安装版行为优先**：pi 1.5.2 与本机源码 HEAD 可能略有差异，本文的行为结论以
  安装版 pty 实测为准，源码只用于确认实现细节与键位表。
- **源码对照**：重点阅读
  `packages/tui/src/{keys,keybindings,components/editor,components/select-list}.ts`、
  `packages/coding-agent/src/core/keybindings.ts`、
  `src/modes/interactive/interactive-mode.ts` 与 `components/` 下的选择器/footer。
- **pty 实测**：`tmux 3.4`，120×40，`PI_OFFLINE=1`，隔离的
  `PI_CODING_AGENT_DIR`。覆盖启动首屏、`Ctrl+O` 展开帮助、多行输入、大粘贴、
  `/` 补全、双击 `Esc` 打开会话树。
- **pith 侧**：以 `src/tui/*` 实现与 `docs/12-tui模块.md` 为准，并用当前 HEAD 的
  Release 构建在 tmux 中实测 regular 模式；fullscreen 行为沿用 `docs/12` 的既有实测记录。

### 实测记录（2026-11-16，pi 1.5.2）

| 操作 | pi 实测结果 |
|---|---|
| 启动 | 两行 logo + 一行快捷键提示 + “Ctrl+O 展开完整帮助”；资源按 Skills 分组 |
| `Ctrl+O` | 展开完整启动帮助与资源清单，并与工具输出展开状态共用 |
| `Ctrl+J` 后继续输入 | 输入区变为两行，高度自适应 |
| 粘贴 13 行文本（bracketed paste） | 输入区显示 `[paste #1 +13 lines]`，不展开正文 |
| 输入 `/` | 菜单固定 5 条，末行 `(1/109)`，条目无 `/` 前缀、带描述 |
| 空输入连按两次 `Esc` | 打开 `Session Tree`，带搜索框、折叠/标签/过滤提示、`(0/0)` 计数 |
| 状态栏 | cwd 含 git 分支、上下文百分比、模型与 thinking、provider 圆括号 |

pith 侧对应行为（2026-11-16 修复前实测；修复后见下）：

| 操作 | pith 实测结果 |
|---|---|
| 启动 | 两行固定提示（版本/模型/cwd、Ctrl-C/Ctrl-D/`/`/`@`/`!`），无 logo、无 git 分支 |
| `Ctrl+J` | **被当作 Enter 提交**（tmux 发送 LF，parser 将 `\n` 映射为 Enter） |
| 粘贴 13 行文本 | **未启用 bracketed paste**，首行被当作 steering 提交给模型，后续行继续留在输入区；模型收到多行内容 |
| 输入 `/` | 菜单 6 条，末行 `(1/17)`，条目带 `/` 前缀 |
| 双击 `Ctrl+C` | 不退出，仍为“清空编辑器” |
| `Ctrl+O`（无工具输出） | 打印 `· 没有可展开的工具输出`，不是全局折叠状态 |
| 状态栏 | token/cache/cost/context/model/thinking；无 git 分支、无会话名、无排队计数 |

补充：`docs/12-tui模块.md` 声称“支持 bracketed paste”，但 `src/tui/` 中没有任何
`ESC[?2004h` 输出；实际只有 parser 能识别 `200~`/`201~` 标记。**文档与实现不一致**，
这是本次评估中优先级最高的输入缺陷。

修复后实测（同日，tmux regular）：

| 操作 | 修复后结果 |
|---|---|
| `Ctrl+J` | 插入换行，不提交；输入区高度增加 |
| 粘贴 3 行 / 13 行 | 保留换行；13 行时显示最后 8 行窗口，未触发请求 |
| `↑`/`↓` | 光标在多行内移动，首/末行边界才翻历史 |
| `Ctrl-U` | 只删除当前行内容 |
| `Ctrl-G` | 外部编辑器返回后保留多行 |
| `Alt-Enter` | 已接入 follow-up；不再误触发中止 |
| 多行 `Enter` | 回显逐行缩进；payload 保留换行 |

## 三、交互能力矩阵

图例：✅ 基本对齐；🟡 子集或行为不同；❌ 缺失。等级：P0 必须先补；P1 应尽快补；
P2 长尾/视觉。

### 3.1 启动、模式与可发现性

| 能力 | pi | pith | 等级 | 说明 |
|---|---|---|---|---|
| 默认 TUI 模式 | fullscreen | **fullscreen** | — | `settings.tuiMode`/`--tui-mode` 可切回 regular |
| regular 模式 | ✅ | ✅ | — | 保留终端 scrollback，pith 明确作为设计选择 |
| fullscreen 模式 | ✅ | ✅ | — | pith 已实现 alt-screen、固定 footer |
| 启动 logo / 版本 | ✅ | ❌ | P2 | 不影响功能 |
| 启动帮助可展开（`Ctrl+O`） | ✅ | ❌ | P1 | pith 的 `/hotkeys` 是硬编码静态文本 |
| 快捷键提示动态生成 | ✅ | ❌ | P2 | pi 从 keybindings 表生成；pith `/hotkeys` 手写 |
| 首启设置 / trust UI | ✅ | 🟡 | P2 | 首次加载项目资源时 y/N 提示；无完整首启向导 |
| 资源清单 | 分组、可折叠 | 分组、平铺 | P2 | pith 已列出 Context/Skills/Prompts |

### 3.2 输入编辑

| 能力 | pi | pith | 等级 | 说明 |
|---|---|---|---|---|
| 多行编辑 | ✅ | ✅ 基础 | — | 多行文本、上下移动、当前行 Home/End、跨行删除、8 行可视窗口 |
| `Shift+Enter` / `Ctrl+J` 换行 | ✅ | ✅ | — | 已协商扩展键；`Ctrl+J` 作为无协议终端回退 |
| 扩展键协议（CSI u / modifyOtherKeys） | ✅ | ✅ | — | 启动 push Kitty flags 1 + modifyOtherKeys；退出/挂起恢复 |
| bracketed paste 启用 | ✅ | ✅ | — | 启动发送 `?2004h`，退出/外部编辑器时恢复 |
| 大粘贴占位符 | ✅ | ✅ | — | `[paste #N +M lines]`，提交/外部编辑器展开 |
| `↑`/`↓` 多行内先移光标行 | ✅ | ✅ | — | 到首/末行后再翻历史 |
| 撤销（`Ctrl+-`） | ✅ | ✅ | — | 连续输入/退格合并为一步 |
| Kill ring / yank（`Ctrl+Y`、`Alt+Y`） | ✅ | ✅ | — | 支持 kill 历史与 yank-pop |
| 按词移动（`Alt+B/F`、`Ctrl+←/→`） | ✅ | ✅ | — | 已绑定方向键与 `Alt-B/F` |
| 删除下一个词（`Alt+D`） | ✅ | ✅ | — | 写入 kill ring |
| 选区复制（`Ctrl+C`） | ✅ | ❌ | P2 | 全屏选择复制 |
| 外部编辑器 | ✅ | ✅ | — | 均为 `Ctrl+G`，保留多行 |
| 输入框边框随模式变色 | ✅ | ❌ | P2 | pi 的 bash 模式/thinking 等级有颜色反馈 |
| 输入历史 | ✅ | ✅ | — | 多行时先移动光标，边界再翻历史 |

### 3.3 提交、队列与运行控制

| 能力 | pi | pith | 等级 | 说明 |
|---|---|---|---|---|
| `Enter` 提交 | ✅ | ✅ | — | |
| 运行中 `Enter` steering | ✅ | ✅ | 🟡 | pith 已有，含补全/历史 |
| `Alt+Enter` follow-up | ✅ | ✅ | — | 运行中队列，空闲等同 Enter |
| `Alt+Up` 取回排队消息 | ✅ | ✅ | — | 复用 `AgentLoop::clear_queue()` |
| 排队消息展示与计数 | ✅ | ✅ | — | 回显消息 + 状态栏 `↳N` 计数 |
| 队列消费模式 | one-at-a-time | one-at-a-time | — | settings `steeringMode`/`followUpMode` 可设 `all` |
| `Esc` 中止 | ✅ | ✅ | — | |
| `Esc` 中止时恢复排队消息 | ✅ | ✅ | — | 中止前合并回编辑器 |
| `Ctrl+C` 清空编辑器 | ✅ | ✅ | — | 运行中不中止任务 |
| 双击 `Ctrl+C` 退出 | ✅ | ✅ | — | 500ms 窗口 |
| `Ctrl+Z` 挂起 | ✅ | ✅ | — | 空闲时可挂起；运行中提示先中止 |
| 双击空 `Esc` 打开会话树 | ✅ | ✅ | — | 500ms 窗口 |
| `Ctrl+D` 空输入退出 | ✅ | ✅ | — | |
| compaction 期间输入排队 | ✅ | 🟡 | P2 | 行为未验证，需要显示“排队中” |
| `!` / `!!` bash 语义 | `!` 进上下文、`!!` 不进 | ✅ 已对齐 | — | `bashExecution` + `excludeFromContext` |
| 自动重试倒计时 | ✅ | 🟡 | P2 | pith 只有一行文本提示 |

### 3.4 补全与选择器

| 能力 | pi | pith | 等级 | 说明 |
|---|---|---|---|---|
| `/` 命令补全 | ✅ | ✅ | — | pith 有模糊匹配、6 条窗口、MCP/skills/templates |
| `@` 文件补全 | ✅ | 🟡 | — | pi 用异步 fd、支持引号路径与高亮；pith 首按 `@` 同步全量索引 |
| 补全项匹配高亮 | ✅ | ❌ | P2 | |
| 模型选择器 | `Ctrl+L`、搜索、保存默认 | `Ctrl+L`/`/model`、输入过滤 | 🟡 | 已有搜索；无“保存为默认” |
| thinking 循环 | `Shift+Tab` | ✅ | — | 支持 off/minimal/low/medium/high/xhigh/max |
| thinking 选择器 | ✅ | 🟡 | P2 | pith 只有命令参数 |
| `/settings` 交互菜单 | ✅ | ✅/🟡 | — | thinking/显隐、inline images、auto-compact、steering/follow-up、TUI mode；非全量 settings |
| `/scoped-models` 多选 | ✅ | ✅ | — | Space/Enter 切换、Ctrl-A/X、Ctrl-S 保存 |
| 会话选择器搜索 | ✅ | ✅ | — | 名称/路径过滤；无排序/named 过滤 |
| 会话重命名/删除 | ✅ | ✅ | — | Ctrl-R 重命名；Ctrl-D 两次删除 |
| 会话显示路径/排序切换 | ✅ | ✅ | — | Ctrl-P 路径；Ctrl-S 排序 |
| 树选择器折叠/标签/过滤 | ✅ | ✅ | — | 过滤、Ctrl-←/→ 折叠、Ctrl-D/T/U/L/A 分组、Alt-L 标签、Alt-T 时间戳 |
| 从历史用户消息 fork | ✅ | ❌ | P2 | pi `app.session.fork` |
| `/reload` 热重载资源 | ✅ | ✅/🟡 | — | 重建 TUI runtime；保留会话，重读 settings/模型/keybindings/主题/资源 |
| `login/logout` 交互选择器 | ✅ | 🟡 | P2 | API key 保存/移除；github-copilot 设备码仍走 CLI |

### 3.5 输出、折叠与渲染

| 能力 | pi | pith | 等级 | 说明 |
|---|---|---|---|---|
| 流式 text/thinking | ✅ | ✅ | — | pith 已做 thinking 行缓冲 |
| `Ctrl+O` 全局展开工具输出 | ✅ | ✅/🟡 | — | fullscreen 全局（含流式 bash）；regular 仅最后一条 |
| regular 模式可收回展开 | ✅ | 🟡 | P2 | 切换后续输出展开/折叠；历史已输出无法回改 |
| 单条工具点击展开 | ✅ | ✅ | — | fullscreen 点击工具块展开/折叠 |
| `Ctrl+T` 隐藏/显示 thinking | ✅ | 🟡 | P2 | 隐藏后续输出；已输出历史不回改 |
| 工具预览方向 | 尾部 | 头部 | P2 | 对构建/日志输出，尾部更有用 |
| 工具耗时/退出码/截断提示 | ✅ | 🟡 | P2 | pith 有耗时与截断，细节较少 |
| diff 渲染 | 词级高亮 + 行号 | 行级 | P2 | pith 只做 `@@`/`+`/`-` |
| Markdown/表格/代码着色 | ✅ | ✅ | — | pith 已覆盖常用语法 |
| LaTeX / mermaid | ✅ | 🟡 | P2 | 行内 LaTeX 常用符号/上下标/frac/sqrt；mermaid 块级树状图 |
| 用户消息 Markdown + 背景 | ✅ | ❌ | P2 | pith 单空格缩进纯文本 |
| 消息时间戳 / OSC 133 | ✅ | ❌ | P2 | 终端 prompt 跳转与 shell 集成 |

### 3.6 状态栏

| 能力 | pi | pith | 等级 |
|---|---|---|---|
| token/cache/cost/context/model/thinking | ✅ | ✅ | — |
| sandbox 状态 | ✅ | ✅ | — |
| git 分支 | ✅ | ❌ | P1 |
| 会话名 | ✅ | ❌ | P1 |
| 上下文百分比颜色阈值 | ✅ | ❌ | P2 |
| 多 provider 时才显示 `(provider)` | ✅ | 🟡 总是显示 | P2 |
| 排队消息数 | ✅ | ❌ | P1 |
| 扩展状态行 | ✅ | ❌ | P2 |
| 滚动条（fullscreen） | ✅ | ✅ | — |
| 鼠标选区复制 | ✅ | ✅ | — | fullscreen 拖选复制到系统剪贴板（OSC 52 兜底） |

### 3.7 全屏导航、鼠标与多媒体

| 能力 | pi | pith | 等级 |
|---|---|---|---|
| `PgUp`/`PgDn`、滚轮 | ✅ | ✅ | — |
| 半页 / 单行滚动 | ✅ | 🟡 | P2 | 支持整页与 3 行（Alt-PgUp/PgDn）；无半页 |
| 上一条/下一条用户消息 | ✅ | ✅ | — | `Ctrl-Shift-Up/Down` |
| 跳到顶部/底部 | ✅ | ✅ | — | `Ctrl-Home/End` |
| transcript 搜索 | ✅ `Ctrl+Shift+F` | ✅ `Ctrl+F`/`/search` | P1（快捷键对齐；pith 仅 fullscreen） |
| 搜索循环/高亮 | ✅ | ✅ | — |
| 选择复制 | ✅ | ❌ | P2 |
| 右键粘贴 | ✅ | ❌ | P2 |
| 点击工具块展开/折叠 | ✅ | ✅ | — | fullscreen transcript 点击 |
| 图片附件（`/image`） | ✅ | ✅ | — |
| `Ctrl+V` 剪贴板图片/文本 | ✅ | ✅/🟡 | — | 图片附件优先，其次文本；不解析文件路径 |
| 拖放图片附加 | ✅ | 🟡 | — | 粘贴/拖放图片路径自动附加；非图片路径未处理 |
| 终端内联图片（Kitty/iTerm2） | ✅ | 🟡 | P2 | regular 支持预览；fullscreen Kitty 需 `PITH_FULLSCREEN_IMAGES=1` |

## 四、关键差距详解

### 4.1 输入编辑：多行与 bracketed paste（P0，主体已修复）

> 2026-11-16 更新：`?2004h`、`Ctrl+J` 换行、多行编辑器、多行渲染与外部编辑器
> 多行已实现；以下保留评估时的现状，供回归对照。剩余项：`[paste #N]` 占位符、
> undo/kill ring、`Shift+Enter` 扩展键协议。

**现状**

- `src/tui/line_editor.hpp` 的 `LineEditor` 只有一个 `std::string buffer_` 与字节光标，
  `move_home/end` 是整行首尾，没有行列模型。
- **bracketed paste 实际上没有启用**：`src/tui/` 没有发送 `ESC[?2004h`，终端不会包裹
  粘贴内容。tmux 实测粘贴 13 行时，首行被当作 steering 提交，模型收到多行文本；
  其余行继续留在输入区。`docs/12-tui模块.md` 的“支持 bracketed paste”只在 parser
  层成立，与真实终端行为不一致。
- 即使终端主动发送了 bracketed paste 标记，`src/tui/key_parser.cpp` 的
  `flatten_paste()` 也会把 `\r`/`\n` 替换为空格，仍然丢失换行结构。
- `Ctrl+J` 发送 LF (0x0A)，`KeyParser` 将 `\n` 与 `\r` 一律映射为 `Enter`，
  因此**按 Ctrl+J 会提交而不是换行**（实测确认）。
- pi 的 `packages/tui/src/components/editor.ts` 维护多行 `EditorState`、撤销快照、
  `[paste #N +M lines]` 占位与粘贴注册表；启动时启用 bracketed paste，提交时
  `getExpandedText()` 还原全文。

**影响**

- 粘贴代码片段、diff、日志、SQL、YAML 会被逐行提交或压成一行，模型收到的内容与
  用户看到的不一致；编码 agent 的高频场景直接受损。
- 多行内容可能被拆成多条用户消息，触发多轮请求与工具调用（实测触发了模型响应）。
- 无法写结构化的多段 prompt；只能用外部编辑器（`Ctrl+G`）绕过，但多一步。
- `↑/↓` 永远翻历史，不能在多行输入中移动光标。

**方案**

实施状态：第 2 项（bracketed paste）、第 3 项的 `Ctrl+J`、第 4 项（多行渲染）已完成；
第 1 项完成多行基础，undo/kill ring/粘贴占位符待补；`Shift+Enter` 依赖按键协议。

1. 新增 `src/tui/editor.{hpp,cpp}`（或把 `LineEditor` 升级为多行，保留旧接口做适配）：
   - `EditorState { std::string text; size_t cursor; }`，按 `\n` 计算行/列；
   - `move_up/down` 保持目标列，`home/end` 为行首/行尾；
   - `undo_stack`（按编辑事务快照，限制 100 条）；
   - `kill_ring`（至少支持 `Ctrl+W`/`Ctrl+U`/`Ctrl+K` 写入，`Ctrl+Y` 取出）；
   - `paste_registry`：超过 10 行或 2000 字符的粘贴注册为占位符，
     `expanded_text()` 在提交/外部编辑器时还原；
   - `render(width, max_rows)` 返回可视行与光标行列，超出高度时按光标滚动。
2. bracketed paste：启动时发送 `ESC[?2004h`，退出/挂起时恢复；parser 改为发出
   `Kind::Paste` 而不是 `Kind::Char`，不再 `flatten_paste`；粘贴内容原样插入或注册占位符。
3. 按键语义：
   - `Enter` 提交；`Ctrl+J` 与识别到的 `Shift+Enter` 插入换行；
   - 多行时 `↑/↓` 先移动光标行，到首/末行再翻历史；
   - `Ctrl+U/K/W` 作用于当前行或词；
   - `Ctrl+J` 不再被当作 `Enter`（parser 先区分 LF 与 CR/Enter，再按协议决定）。
4. 渲染适配：
   - `App::footer_lines()` 输出多行输入区，最多 8–10 行，超出内部滚动；
   - regular 模式保存 `footer_height_`，`erase_footer_locked()` 按上次高度擦除，
     避免残影；fullscreen 光标行改为 `input_row + cursor_row`；
   - resize 后强制重绘。
5. 测试：多行插入/删除/上下移动/Home/End、粘贴占位与展开、UTF-8/CJK 宽度、
   超长行水平滚动、历史边界、undo 分组、`Ctrl+J` 不提交。

### 4.2 按键协议：无法表达 pi 的默认键位（P0，已修复主体）

> 2026-11-16 更新：CSI-u、xterm modifyOtherKeys、`ESC[Z`、Alt+字符/方向、
> Kitty 功能键码已实现；启动/退出协商 Kitty flags 与 modifyOtherKeys。
> 以下保留评估时的现状。

**现状**

- `Key::Kind` 只列了少量命名键与 Ctrl+字母；`Keybindings::parse_binding()` 明确拒绝
  `alt+`/`shift+`（`src/tui/keybindings.hpp` 注释）。
- `KeyParser` 只处理基础 CSI（方向/Home/End/Delete/PgUp/PgDn）、SGR 鼠标、bracketed
  paste 与 UTF-8；`ESC[Z`（Shift+Tab）落入 `Unknown`。
- 对 `ESC\r`（Kitty 的 Shift+Enter 映射、Alt+Enter 的常见编码）会拆成
  `Escape + Enter`。运行中 `Escape` 会触发中止，这是**误操作风险**。
- pi 在 `packages/tui/src/keys.ts` 与 `terminal.ts` 中协商 Kitty keyboard protocol
  （`CSI > flags u` + `CSI ? u` 查询），超时回退 xterm `modifyOtherKeys`
  （`CSI > 4 ; 2 m`），退出时恢复；并识别 tmux/Ghostty 的 `\x1b\r`、`\n`
  等 Shift+Enter 变体。启动时若 tmux `extended-keys` 关闭会给出警告。

**影响**

- pi 的默认键位中大量使用组合键：`Shift+Tab`（thinking 循环）、`Alt+Enter`
  （follow-up）、`Alt+Up`（dequeue）、`Ctrl+Shift+P`（上一个模型）、
  `Ctrl+Shift+F`（搜索）、`Ctrl+←/→`（按词移动）、`Alt+B/F`、`Ctrl+-`（undo）。
  pith 要么不支持，要么误识别成基础键。
- 用户从 pi 迁移时最危险的是 `Alt+Enter`：pith 会先中止当前任务。

**方案**

1. 扩展 `Key`：增加 `modifiers` 位掩码（Ctrl/Alt/Shift/Meta）、`Paste` 事件类型、
   可选的 `base_key`；保留现有 `Kind` 兼容。
2. 扩展 `KeyParser`：
   - 解析 CSI u（`ESC [ code ; mods u`，含 Kitty 的 `mods:event`）；
   - 解析 xterm modifyOtherKeys（`ESC [ 27 ; mods ; code ~`）；
   - 解析 `ESC[Z` → `shift+tab`；
   - 在协议未启用时，识别 `ESC\r`、`\n` 等 Shift+Enter 变体，至少不让它们变成
     “中止 + 换行”；
   - `key_id()` 生成 `ctrl+shift+p`、`alt+enter`、`shift+enter` 等。
3. 终端协商（新增 `src/tui/keyboard_protocol.{hpp,cpp}` 或在 `RawTerminal` 内实现）：
   - 启动查询 Kitty flags，超时（如 150ms）回退 modifyOtherKeys level 2；
   - 退出/挂起时恢复（`CSI < u`、`CSI > 4 ; 0 m`）；
   - 检测 `$TMUX` 且 `extended-keys` 未开启时，在启动提示里给出一次性警告；
   - 保留 `Ctrl+J` 作为所有终端的可靠换行回退。
4. `Keybindings::parse_binding()` 接受多修饰键组合；默认表按 pi 对齐（见 5.3）。
5. 测试：CSI u / modifyOtherKeys / `ESC\r` / Shift+Tab / Alt+方向 / tmux 包裹序列；
   无协议终端下 `Ctrl+J` 仍可换行。

### 4.3 运行中队列：只有 steer（P1，已修复主体）

> 2026-11-16 更新：follow-up（`Alt+Enter`）、dequeue（`Alt+Up`）、`Esc` 中止恢复
> 队列已实现；仍保留 pi 的逐条消费差异。以下保留评估时的现状。

**现状**

- `AgentLoop` 已实现 `steer()`、`follow_up()` 与 `QueueMode`（`src/agent/loop.{hpp,cpp}`），
  RPC 也暴露了 `follow_up` 与模式设置；但 TUI 只调用 `steer()`。
- `App::handle_steering_key()` 的 `Enter` 固定走 `submit_steering()`；没有 `Alt+Enter`。
- `App::handle_key()` 在运行中把 `Ctrl+C` 与 `Esc` 都映射为 `loop_.abort()`；
  `Esc` 中止后不会把已排队的 steering 恢复到编辑器。
- pi 的 `interactive-mode.ts`：`Alt+Enter` → follow-up，`Alt+Up` → 把所有队列
  合并回编辑器；`Esc` 中止前调用 `restoreQueuedMessagesToEditor({abort:true})`；
  排队消息显示在输入区上方，并提示 `Alt+Up to edit all queued messages`。

**影响**

- 用户无法表达“这轮先跑完，再处理这条”的 follow-up 语义，只能再发一条 steering，
  可能打断当前工具批。
- 误中止后排队内容留在 loop 里或丢失，需要重新输入。
- 与 pi 的队列默认模式（one-at-a-time）不同，多条 steering 会一次性注入。

**方案**

1. 复用已有的 `AgentLoop::clear_queue()`（线程安全，返回 steering + follow_up），
   无需新增 API；只在主线程按键路径调用。
2. TUI（已实现）：
   - `Alt+Enter` → `loop_.follow_up(expanded_text)`；
   - `Alt+Up` → `clear_queue()` 合并回编辑器（保留当前草稿，用空行分隔）；
   - `Esc` 中止时先取回队列再 `abort()`；
   - 回显 `↳ queued follow-up` 与“已取回 N 条”提示。
3. 待补：输入区上方的持久排队清单/计数；compaction 期间排队提示；
   默认队列模式从 settings 读取（对齐 pi 的 `one-at-a-time`）。

### 4.4 输出折叠：thinking 与工具（P1）

> 2026-11-16 更新：`Ctrl-T` 可隐藏后续 thinking；`Ctrl-O` 在 fullscreen 下全局
> 展开/折叠已记录的工具块。剩余：流式 bash 块、regular 回改、单条点击展开。

**现状**

- `App::toggle_tool_output()` 只维护一个 `LastToolOutput`；regular 模式展开后
  `emit_line` 追加，无法收回；fullscreen 也只回改最后一条。
- thinking 增量在 `render_event()` 中直接按暗色行输出，没有折叠状态。
- pi：`Ctrl+O` → `setToolsExpanded()` 遍历 chat/resources/pending 容器，
  对所有可展开组件统一设置；`Ctrl+T` → `setHideThinkingBlock()` 遍历
  `AssistantMessageComponent`，并把偏好写入 settings。

**影响**

- 长任务中 thinking 与工具输出占满屏幕，用户无法一键收起。
- 想回看某一条工具输出时，pith 只能展开最后一条；更早的只能等完整会话导出。

**方案**

1. 把 transcript 从“纯字符串行”升级为“行块 + 元数据”：
   ```cpp
   struct TranscriptBlock {
     enum class Kind { Text, Thinking, Tool, Diff };
     Kind kind;
     std::size_t start_line;
     std::size_t line_count;
     std::vector<std::string> collapsed;
     std::vector<std::string> expanded;
     bool expanded = false;
   };
   ```
   fullscreen 重绘时按 block 选择内容；regular 模式保留“只影响后续输出”的限制并提示。
2. `Ctrl+O` 切换全局 `tools_expanded_`，遍历所有 Tool/Diff block；`Ctrl+T` 切换
   `hide_thinking_`，Thinking block 折叠为一行 `Thinking...`。
3. 鼠标点击 block 头切换单条；保留 `Ctrl+O` 的全局语义。
4. `settings.hideThinkingBlock` 持久化；启动时应用。

### 4.5 默认模式与全屏导航（P1）

> 2026-11-16 更新：默认模式已改为 fullscreen；全屏导航/滚动条/选择复制仍未补。
> 以下保留评估时的现状。

**现状**

- ~~pi `SETTINGS_DEFAULTS.tuiMode = "fullscreen"`；pith `cli::Args::tui_mode = "regular"`~~
  **已修复**：pith 默认 fullscreen，`--tui-mode regular` 可回退。
- pith fullscreen 已支持 `PgUp/PgDn`、滚轮、点击选择器、点击内容回最新、搜索；
  但没有半页/单行/顶端/底端/上一条用户消息跳转，也没有滚动条与选择复制。
- pi 的 `tui.altScreen.*` 默认表包含 page/halfPage/line/previousPrompt/nextPrompt/
  search/searchNext/searchPrevious/top/bottom。

**影响**

- 全屏长会话中键盘导航效率仍低；regular 模式保留终端原生回滚。

**方案**

1. `Settings::tui_mode` 缺省改为 `fullscreen`；`--tui-mode regular` 保留；
   README/docs 增加迁移说明。
2. fullscreen 导航补：
   - `Ctrl+U/D` 或 `Alt+U/D` 半页（避免与编辑器冲突，按 pi 默认表配置）；
   - `Ctrl+↑/↓` 上一条/下一条用户消息（需在 transcript 中记录 user block 起点）；
   - `Home/End` 或 `g/G` 顶端/底端（在输入为空时）；
   - 滚动条（可选，宽度 1 列，显示位置）；
   - `Ctrl+Shift+F` 搜索，保留 `Ctrl+F` 兼容。
3. 选择复制：先做 fullscreen 的选择高亮 + OSC 52/剪贴板复制；regular 交给终端原生选择。

### 4.6 状态栏与信息（P1）

**现状**

- `format_status_line()` 只有 token/cache/cost/context/provider/model/thinking/sandbox；
  没有 git 分支、会话名、排队数；上下文百分比没有 70%/90% 颜色阈值；
  provider 总是显示，pi 只在多 provider 时显示。
- pi `footer.ts` 会取 `getGitBranch()`、`getSessionName()`、`getExtensionStatuses()`，
  并按宽度截断、分色。

**方案**

1. `StatusInfo` 增加 `git_branch`、`session_name`、`queued_count`、`provider_count`。
2. git 分支异步获取并缓存（cwd 变化/会话切换时失效），不要在每帧同步执行 git。
3. `format_status_line()`：
   - 左：tokens/cache/cost/context + 排队数；
   - 右：`(provider) model • thinking • sandbox`；
   - context >70% warning、>90% error；
   - 多 provider 才显示 provider。
4. 单测覆盖宽窄终端、CJK 路径、超长 model 名。

### 4.7 选择器与设置（P1）

**现状**

- model/session/tree picker 都是 `vector + selected`，无搜索输入、无动作键
  （重命名/删除/排序/折叠/标签/过滤），只支持上下与确认/取消。
- 没有 `/settings` 菜单；UI 偏好（隐藏 thinking、图片显示、输出 padding、
  安静启动等）没有持久化入口。
- `/hotkeys` 是硬编码文本，键位改动后容易过时。

**方案**

1. 抽一个 `Selector` 基类/组件：
   - 搜索 Input（复用 `LineEditor` 或简化版）；
   - 过滤（fuzzy，可复用 `completion.cpp` 的 `match_score`）；
   - 分页窗口、循环选择、鼠标命中、底部动作提示；
   - 动作回调表（confirm/cancel/rename/delete/fold/toggle）。
2. 先套到 model/session/tree：
   - model：`Ctrl+L` 打开、搜索、`Ctrl+S` 保存默认；
   - session：搜索、`Ctrl+R` 重命名、`Ctrl+D` 删除（二次确认）、`Ctrl+S` 排序、
     `Ctrl+P` 路径、`Ctrl+N` named 过滤；
   - tree：`Ctrl+←/→` 折叠/展开、`Shift+L` 标签、`Shift+T` 标签时间戳、
     `Ctrl+D/T/U/L/A` 过滤、输入即搜索。
3. `/settings` 菜单：分组（Model/Thinking/UI/Tools/Cache），复用 Selector；
   写回 `settings.json`，并支持 `Tab` 切换 global/project scope（对齐 pi）。
4. `/hotkeys` 改为从 `Keybindings` 表生成，显示实际生效键位。

## 五、推荐方案

### 5.1 设计原则

1. **先协议，后 UI。** 按键协议是所有组合键的前提；不先做，后面的键位表无法落地。
2. **编辑层纯逻辑。** `Editor` 不碰终端，便于单测与外部编辑器复用。
3. **渲染层保持自研。** 不引入 ftxui/ncurses；沿用现有 ANSI 行与 footer 组件树，
   只补“行块元数据 + 动态高度”。
4. **对齐习惯，不复刻像素。** 键位、语义、信息结构 1:1；颜色/logo/动画不做硬要求。
5. **保留 regular。** 默认 fullscreen 对齐 pi，但 regular 作为“终端原生 scrollback”
   模式保留，并明确两者能力差异。

### 5.2 目标架构

```text
┌─────────────────────────────────────────────┐
│ KeyParser（CSI u / modifyOtherKeys / paste） │
├─────────────────────────────────────────────┤
│ Keybindings（多修饰键、动态提示）            │
├─────────────────────────────────────────────┤
│ Editor（多行、undo、kill ring、paste 注册）  │
├─────────────────────────────────────────────┤
│ QueueController（steer/follow-up/dequeue）   │
├─────────────────────────────────────────────┤
│ TranscriptModel（block 元数据、折叠状态）    │
├─────────────────────────────────────────────┤
│ Renderer（regular sticky footer / fullscreen）│
└─────────────────────────────────────────────┘
```

### 5.3 M8：输入与运行控制（P0，约 7–10 人日）

**目标**：多行编辑、大粘贴、pi 默认组合键、follow-up/dequeue、Esc/Ctrl+C 语义、
thinking/工具折叠、默认 fullscreen。

> 2026-11-16 进度：多行编辑、`Ctrl+J`/`Shift+Enter`、bracketed paste、占位符、
> 多行渲染、外部编辑器多行、CSI-u/modifyOtherKeys 协议、follow-up/dequeue、
> Esc 恢复队列、Ctrl+C 双击退出、Ctrl+Z 挂起、默认 fullscreen、fullscreen 全局
> 工具折叠（含流式 bash）、队列逐条消费/计数、undo/yank、全屏翻页/顶底/用户消息跳转、
> 滚动条、model/session/tree 选择器过滤、`/settings` 菜单、yank-pop、工具块点击、
> `Ctrl-V` 剪贴板图片/文本、`/scoped-models`、会话重命名/删除/排序/路径切换、`/reload`、
> 树折叠/过滤/标签、拖放图片路径、鼠标拖选复制、`/import`/`/copy`、`/login`/`/logout`、
> `/bug`/`/share`/`/changelog`、行内 LaTeX、首启 trust 提示、inline/auto-compact
> 设置已完成并通过单测/tmux 冒烟；剩余：regular 历史回改、mermaid 复杂布局、
> extension UI 事件。

任务：

1. `key_parser.{hpp,cpp}`：`Key.modifiers`、`Kind::Paste`、CSI u、
   modifyOtherKeys、`ESC[Z`、`ESC\r` 兼容；`key_id()`/`parse_binding()` 支持组合键。
2. `terminal.{hpp,cpp}` 或新 `keyboard_protocol`：Kitty/modifyOtherKeys 协商与恢复；
   tmux `extended-keys` 检测与警告。
3. `keybindings.cpp` 默认表对齐 pi：

   | action | 默认键 |
   |---|---|
   | `app.interrupt` | `escape` |
   | `app.clear` | `ctrl+c` |
   | `app.exit` | `ctrl+d` |
   | `app.suspend` | `ctrl+z` |
   | `app.thinking.cycle` | `shift+tab` |
   | `app.model.cycleForward` / `Backward` | `ctrl+p` / `ctrl+shift+p` |
   | `app.model.select` | `ctrl+l` |
   | `app.tools.expand` | `ctrl+o` |
   | `app.thinking.toggle` | `ctrl+t` |
   | `app.message.followUp` | `alt+enter` |
   | `app.message.dequeue` | `alt+up` |
   | `app.editor.external` | `ctrl+g` |
   | `app.message.copy` | `ctrl+x` |
   | `tui.input.newLine` | `shift+enter`、`ctrl+j` |
   | `tui.editor.undo` | `ctrl+-` |
   | `tui.editor.cursorWordLeft/Right` | `alt+left`、`ctrl+left` / `alt+right`、`ctrl+right` |
   | `tui.editor.deleteWordForward` | `alt+d` |
   | `tui.editor.yank` | `ctrl+y` |
   | `tui.altScreen.search` | `ctrl+shift+f`（保留 `ctrl+f`） |

   保留 pith 现有 `ctrl+x` 复制、`ctrl+f` 搜索兼容。
4. `editor.{hpp,cpp}`：多行、undo、kill ring、paste 注册、可视行渲染。
5. `app.cpp`：输入区动态高度、光标行、`Ctrl+J`/`Shift+Enter`、`↑/↓` 行优先、
   粘贴原文；`Alt+Enter`/`Alt+Up`；`Esc` 恢复队列；`Ctrl+C` 单击清空/双击退出
   （500ms 窗口）；`Ctrl+Z` 挂起与 `SIGCONT` 恢复；全局 `Ctrl+O`、`Ctrl+T`。
6. `agent/loop`：`take_queued()`、`queued_messages()`；默认 `one-at-a-time`。
7. settings：`tuiMode` 缺省 fullscreen、`hideThinkingBlock`、`steeringMode`、
   `followUpMode`。
8. 单测与 pty 冒烟（见第八节）。

**验收**：paste 13 行显示占位并提交完整内容；`Ctrl+J` 两行输入；`Alt+Enter`
运行中排队且不中止；`Alt+Up` 取回；`Esc` 中止并恢复队列；`Ctrl+C` 两次退出；
`Ctrl+O` 全局展开；`Ctrl+T` 折叠 thinking；默认进入 fullscreen。

### 5.4 M9：状态、设置与选择器（P1，约 8–12 人日）

1. 状态栏：git 分支（异步缓存）、会话名、排队数、context 颜色阈值、多 provider 逻辑。
2. `Selector` 基类 + model/session/tree 搜索与动作键。
3. `/settings` 菜单与持久化；`/hotkeys` 动态生成。
4. `Ctrl+L` 模型选择器、`Shift+Tab` thinking 循环。
5. `Ctrl+O` 的 regular 模式限制提示；单条工具点击展开（fullscreen）。
6. `docs/12-tui模块.md`、README 更新交互表与限制。

### 5.5 M10：全屏导航、图片与视觉（P1/P2，约 8–12 人日）

1. fullscreen：半页/单行/上一条 prompt/顶/底、滚动条、搜索快捷键。
2. 选择复制与右键粘贴（优先 Linux X11/Wayland；macOS 走 pbcopy）。
3. `Ctrl+V` 剪贴板：图片 → 附件，文件路径 → `@file`，文本 → 插入；
   拖放文件（bracketed paste 中的 `file://` 或路径列表）。
4. 用户消息 Markdown + 背景；thinking 折叠行；工具预览尾部；diff 词级高亮。
5. 可选：内联图片（Kitty/iTerm2）、OSC 133、时间戳。

### 5.6 M11：生态长尾（P2，按需）

mermaid/首启设置/logo、extension UI 事件。
这些不阻塞核心交互对齐，建议等 M8–M10 稳定后再做。

## 六、关键接口草案

```cpp
// key_parser.hpp
struct Key {
  enum class Kind { /* 现有 + Paste */ };
  Kind kind;
  std::string text;
  unsigned modifiers = 0; // Ctrl=1, Alt=2, Shift=4, Meta=8
  char ctrl = 0;
  MouseEvent mouse{};
};

// editor.hpp
class Editor {
public:
  void insert(std::string_view text);
  void insert_paste(std::string_view text);       // 大粘贴注册占位符
  void newline();
  void undo();
  void yank();
  void move_up();
  void move_down();
  [[nodiscard]] std::string expanded_text() const;
  [[nodiscard]] std::vector<std::string> render(std::size_t width,
                                                std::size_t max_rows,
                                                std::size_t& cursor_row,
                                                std::size_t& cursor_col) const;
};

// agent/loop.hpp
struct QueueSnapshot {
  std::vector<std::string> steering;
  std::vector<std::string> follow_up;
};
[[nodiscard]] QueueSnapshot queued_messages() const;
[[nodiscard]] QueueSnapshot take_queued();
```

```cpp
// transcript block（fullscreen）
struct TranscriptBlock {
  enum class Kind { Text, Thinking, Tool, Diff, User };
  Kind kind;
  std::size_t start_line;
  std::size_t line_count;
  std::vector<std::string> collapsed;
  std::vector<std::string> expanded;
  bool is_expanded = false;
};
```

## 七、兼容、回退与风险

| 风险 | 缓解 |
|---|---|
| bracketed paste 被终端忽略导致多行粘贴逐行提交 | 已发送 `?2004h` 并在退出/外部编辑器时恢复；回归测试覆盖 tmux 与常见终端 |
| `Ctrl+J` 被当作 Enter 提交 | parser 区分 LF 与 CR，按配置映射为 newline；保留 `Shift+Enter` |
| tmux/SSH 不支持扩展键协议 | 启动协商失败自动回退；`Ctrl+J` 始终可换行；检测 tmux `extended-keys` 并提示 |
| `Alt+Enter` 在旧终端被拆成 `Esc+Enter` | 已识别 `ESC+CR/LF` 为 Alt+Enter，不再先执行 Esc 中止；已接入 follow-up |
| 多行输入导致 regular 粘性区残影 | 记录 `footer_height_`，按上次高度擦除；resize 强制重绘；输入区最多 8–10 行 |
| 默认 fullscreen 改变 scrollback 习惯 | settings/`--tui-mode regular` 可回退；迁移文档说明；regular 保留 |
| fullscreen 选择与终端原生选择冲突 | 默认 `copyOnSelect` 可配置；提供右键/快捷键复制；regular 用终端原生 |
| `Ctrl+Z` 挂起与 worker 线程 | 挂起前 restore 终端、忽略 SIGINT，`SIGCONT` 后重新 enable 并重绘；不要在挂起期间写 stdout |
| 队列 dequeue 与 loop 消费竞争 | `take_queued()` 加锁；仅在主线程调用；消费后 UI 立即刷新 |
| 大粘贴占用内存 | paste registry 限制 20 条 / 1 MiB，超出直接截断并提示 |
| 全局折叠在 regular 无法回改历史 | regular 只影响后续输出并显示提示；完整回改仅在 fullscreen |

## 八、验收与对拍

### 8.1 单元测试

- `test_tui`：KeyParser（CSI u、modifyOtherKeys、`ESC[Z`、`ESC\r`、粘贴、鼠标）、
  Editor（多行、undo、kill ring、粘贴占位、CJK 宽度）、Keybindings（组合键解析与
  默认表）、format（git/排队/context 颜色、宽窄终端）。
- `test_agent`：`take_queued()` 与 `follow_up` 的并发/消费顺序、one-at-a-time。
- `test_session`：不受影响。

### 8.2 pty 冒烟（tmux）

```bash
# fullscreen 基础
tmux new -d -s pith 'pith --mode tui --tui-mode fullscreen --no-mcp'
tmux send-keys -t pith '第一行' C-j '第二行' Enter
tmux capture-pane -p -t pith

# 大粘贴
seq 1 13 > /tmp/paste13.txt
tmux load-buffer -b p13 /tmp/paste13.txt
tmux paste-buffer -p -b p13 -t pith       # 期望 [paste #1 +13 lines]

# 组合键（tmux 需 set -g extended-keys on；否则用 Ctrl+J 回退）
tmux send-keys -t pith M-Enter            # follow-up
tmux send-keys -t pith M-Up               # dequeue
tmux send-keys -t pith C-o                # 全局工具展开
tmux send-keys -t pith C-t                # thinking 折叠
tmux send-keys -t pith Escape             # 中止并恢复队列
tmux send-keys -t pith C-c; tmux send-keys -t pith C-c   # 双击退出
```

### 8.3 与 pi 对拍

- 用同一 tmux 尺寸、同一组按键序列，分别对 pi 与 pith `capture-pane`，
  比较文本（忽略颜色）：输入区行数、粘贴占位、排队提示、状态栏字段、菜单计数。
- 重点回归：`Alt+Enter` 不中止、`Ctrl+C` 双击退出、`Ctrl+O` 全局折叠、
  多行输入下 `↑/↓` 先移行、`Esc` 恢复队列。

### 8.4 性能

- 10k 行粘贴插入 <100ms；渲染只处理可视行；文件索引异步化（当前首次 `@`
  同步递归，超大仓库会卡顿）。
- 状态栏 git 分支不得每帧同步执行；缓存 + 失效重取。

## 九、暂缓 / 不做

| 项目 | 原因 |
|---|---|
| 复刻 pi-tui 的组件树与差分渲染 | 与现有 ANSI 行渲染架构冲突，收益主要在动画/滚动性能 |
| 完整 extension UI 事件 | 依赖扩展运行时，属于后续生态 |
| 图片生成、share/bug/changelog | 与核心编码交互弱相关 |
| LaTeX/mermaid/3D logo/彩蛋 | 视觉长尾，不影响日常操作 |
| Windows ConPTY | 当前目标 Linux/macOS |

## 十、结论

pith 的 TUI 已经不是“缺功能”，而是**在输入与运行控制这两个最高频的环节上落后于 pi**。
按投入产出排序，应先做：

1. **按键协议 + 多行编辑 + 大粘贴**（否则所有组合键与粘贴场景都无法对齐）；
2. **follow-up/dequeue + Esc 恢复队列 + Ctrl+C 双击退出**（运行控制语义）；
3. **thinking/工具全局折叠**（长任务可读性）；
4. **默认 fullscreen 与状态栏/选择器增强**（第一印象与信息密度）；
5. 图片/内联/LaTeX 等视觉长尾最后做。

完成 M8 后，pith 的日常交互即可与 pi 基本同手感；M9–M10 补齐后，除扩展生态与
多媒体外，用户不需要再记忆两套操作。
