# tui：main-screen 交互界面

> 不使用 alt-screen：对话与工具输出按行追加到终端 scrollback，底部只有一行输入框。
> 目标是小而稳的 REPL，而不是完整复刻 pi 的 3 万行组件树。

## 一、启动

```bash
# 显式进入
pi --mode tui
pi --mode tui --session /tmp/demo.jsonl --cwd ./repo

# 无 prompt 且 stdin/stdout 都是 TTY 时默认进入
pi
pi -c
```

- 复用 print/json/rpc 的装配：provider、工具、会话、系统提示完全一致。
- stdin 或 stdout 不是 TTY 时拒绝启动（退出码 2），避免把 ANSI 写入管道。

## 二、界面

```
pi_cpp  ·  deepseek-flash  ·  /path/to/repo
Ctrl-C 中止  ·  Ctrl-D 退出  ·  /exit 退出
› 输入你的问题
```

- 用户输入回显为 `› 文本`；assistant 文本流式输出。
- 工具调用显示为：

```
⏺ bash {"command":"ls"}
  ⎿ src
    tests
    CMakeLists.txt
```

- 工具结果最多显示 3 行、每行 160 字符；完整内容仍在会话文件里，可用 read 查看。
- 每轮结束显示 `✓ 完成` / `■ 已中止` / `✗ <错误>`，随后重新出现输入框。

## 三、按键

| 按键 | 行为 |
|---|---|
| `Enter` | 提交 |
| `Ctrl-C` | 空闲：清空输入；运行中：中止当前轮 |
| `Ctrl-D` | 空输入时退出；否则删除光标处字符 |
| `←` / `→` | 左右移动（UTF-8 安全） |
| `Ctrl-B` / `Ctrl-F` | 同左/右 |
| `Home` / `End`、`Ctrl-A` / `Ctrl-E` | 行首/行尾 |
| `Backspace` / `Delete` | 删除前/后一个码点 |
| `Ctrl-K` / `Ctrl-U` | 删到行尾/行首 |
| `Ctrl-W` | 删除前一个词 |
| `↑` / `↓`、`Ctrl-P` / `Ctrl-N` | 历史记录 |
| 粘贴 | 支持 bracketed paste；换行折叠为空格 |
| `/compact [instructions]` | 手动压缩上下文 |
| `/session` | 查看消息数、上下文占用与自动压缩状态 |
| `/model` | 列出当前模型与前 20 个可用模型 |
| `/model <pattern>` | 热切换模型（provider/id 或模糊匹配） |
| `/tree` | 显示当前会话树（只读，* 为叶子） |
| `/sessions` | 列出当前目录最近会话（只读） |

输入框按显示宽度水平滚动，CJK/emoji 不会被截断或错位。

## 四、实现结构

```
src/tui/
├── terminal.{hpp,cpp}     termios 原始模式 RAII、TIOCGWINSZ
├── key_parser.{hpp,cpp}   字节流 → 按键（CSI、bracketed paste、UTF-8 分片）
├── line_editor.{hpp,cpp}  纯逻辑单行编辑器 + 历史
├── app.{hpp,cpp}          main-screen 渲染、线程、信号、输入循环
└── run.cpp                模式入口
```

- **主线程**：`poll` stdin 与自建唤醒管道；处理按键、重绘输入框、响应 SIGWINCH。
- **工作线程**：跑 `AgentLoop::run`，事件直接渲染到 stdout；结束时唤醒主线程。
- 所有终端写操作共用一把 `io_` 锁，避免流式文本与输入框重绘交错。
- SIGWINCH/SIGTERM/SIGHUP 通过自管道唤醒，信号处理函数只做 `write` 与原子标记。
- 退出时中止在跑任务、join 工作线程、恢复 termios。

## 五、渲染策略

- 流式文本原样追加，不解释 markdown（代码块、表格暂按纯文本显示）。
- 输入框重绘：`\r` + `ESC[2K` 清行，再输出可视窗口；光标按显示宽度回退。
- 历史输出不重绘，终端 resize 只影响输入框；已有行交给终端自身换行。
- `NO_COLOR` 环境变量可关闭 ANSI 颜色。

## 六、测试

```bash
ctest --test-dir build --output-on-failure
./build/tests/test_tui
```

离线用例覆盖：ASCII/UTF-8 插入与退格、跨码点移动、词移动、删词、历史去重与草稿恢复、
CSI 方向键/Delete/Home/End、UTF-8 分片、bracketed paste、单独 ESC。

真实终端冒烟（`script` 分配 pty）：

```bash
(sleep 1; printf '只回复：OK\r'; sleep 15; printf '\x04') \
  | script -q /dev/null ./build/pi --mode tui --no-thinking
```

2026-11-14 实测：输入 `只回复：OK`，界面流式输出 `OK`，随后 `✓ 完成` 并重新出现输入框，
Ctrl-D 正常退出。

## 七、限制

- 没有 alt-screen、鼠标、搜索、主题、图片、LaTeX。
- 运行中除 Ctrl-C 外不接收输入（暂不支持边跑边 steer；该能力在 RPC 模式可用）。
- 不支持多行编辑；粘贴内容折叠为单行。
- 不做 markdown 渲染与语法高亮。
- 斜杠命令：`/exit`、`/model`、`/compact`、`/session`，以及 skills（`/skill:name`）与 prompt templates（`/review`）。
- 会话热切换未实现；`/tree`、`/sessions` 为只读。可用 `--session <id>` / `--fork <id>` 重新进入。
- 历史输出无法在 resize 后重排（main-screen 的固有取舍）。
- 暂不支持 Windows ConPTY；目标平台为 Linux/macOS 终端与 tmux。
