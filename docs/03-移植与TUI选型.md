# 直接移植评估 + C/C++ TUI 选型

> 前置：`docs/01-技术选型评估.md`、`docs/02-pi-净室重制方案.md`
> 结论：直接移植可行，但**只移植内核，不移植 TUI**；TUI 用 FTXUI/replxx 重写精简版。

## 一、直接移植（放弃净室）

### 1.1 法律前提

pi 是 MIT。直接翻译/改写源码是合法衍生作品，**唯一义务是保留原版权声明与许可文本**：

```
Copyright (c) Earendil Inc. & Contributors
Licensed under the MIT License
```

在 `NOTICE` 或 `LICENSES/pi-MIT.txt` 中保留即可。**如果不能接受保留 MIT 声明，就不能直接移植，必须回到净室路线。**

### 1.2 移植边界的实测数据

pi `src/` 共约 24.6 万行 TS。按移植价值切分：

| 模块 | 行数 | 移植建议 | 理由 |
|---|---:|---|---|
| `agent/`（loop + types） | 2,555 | ✅ 全量 | 核心，语义清晰 |
| `coding-agent/core/agent-session.ts` | 4,579 | ✅ 全量 | 会话编排/steering/abort 都在这里 |
| `coding-agent/core/session-manager.ts` | 2,036 | ✅ 全量 | 树形 JSONL |
| `coding-agent/core/tools/` | 5,110 | ✅ 全量 | 6 个工具 + diff/截断 |
| `coding-agent/core/compaction/` | 1,673 | ✅ 全量 | 上下文压缩 |
| `coding-agent/core/model-*`、`provider-composer` | ~2,500 | ✅ 精简 | 只要解析/路由，不要 UI |
| `coding-agent/core/settings-*`、`auth-storage` | ~2,000 | ⚠️ 重写 | Node 路径/凭证存储要换 |
| `coding-agent/core/extensions/` | 5,147 | ❌ 跳过 | TS 模块加载，C++ 不适用 |
| `coding-agent/core/package-manager.ts` | 2,967 | ❌ 跳过 | npm/git 包管理 |
| `ai/src/api/` | 14,065 | ⚠️ 只取 2 家 | 只移植 openai + anthropic，其余删 |
| `ai/src/providers/` | 4,023 | ⚠️ 按需 | 模型目录可裁剪 |
| `ai/src/auth/` + `oauth` | 3,820 | ❌ 跳过 | 先只支持 API key |
| `modes/rpc/` | ~1,500 | ✅ 全量 | 协议对拍的关键 |
| `modes/print / json` | 少量 | ✅ 全量 | 最简接口 |
| **`tui/`** | **20,062** | ❌ **不移植** | 自研终端框架，成本极高 |
| **`modes/interactive/`** | **22,697** | ❌ **重写** | 7,302 行的 interactive-mode + 十几个选择器 |

**可移植内核合计约 2.2-2.5 万行 TS**，比全量少 90%。

### 1.3 移植的真实成本

不是"1 行 TS ≈ 1 行 C++"这么简单，主要摩擦点：

| TS 机制 | C++ 对应 | 风险 |
|---|---|---|
| `async/await` + Promise | C++20 协程 / 回调 + 线程 | ⚠️ 高，容易写出回调地狱 |
| `AsyncGenerator` 流式 | 回调 sink / 协程 generator | ⚠️ 中 |
| discriminated union + Zod | `std::variant` + JSON Schema 校验 | 中 |
| `AbortSignal` | `std::stop_token` | 低 |
| Node `fs`/`child_process` | POSIX + `std::filesystem` | 低 |
| `undici` 的 SSE 处理 | libcurl + 自写 SSE 分帧 | 中（分帧/重连/背压） |
| Ink 风格的 TUI | 见第二节 | 高，但可绕过 |
| vitest 快照测试 | GoogleTest/Catch2 + 录制的 wire fixture | 低 |

**估算：2.5 万行 TS → 2.8-3.2 万行 C++，4-6 周（1 人 + AI 辅助），含测试。**
比自研 M0（9k 行 / 6-8 周）快约 30%，且功能对等度更高；代价是要读懂 2.5 万行 TS 并把隐式约定补全。

### 1.4 推荐的移植顺序（每步可运行）

1. `agent/types` + `agent/agent-loop` → 用假 provider 跑通纯文本单轮
2. `session-manager` + `messages` → JSONL 读写、分支
3. `ai/api/openai` + SSE → 真模型跑通
4. `core/tools/{read,write,edit}` → 工具调用闭环
5. `core/tools/{bash,grep,find,ls}` + 截断/二进制检测
6. `compaction` + system prompt/AGENTS.md
7. `modes/print` + `json` → 第一轮对拍
8. `modes/rpc` → 与 pi 客户端对拍
9. `ai/api/anthropic`

移植时**用行为测试锁语义**：每移植一个模块，先跑 pi 生成 fixture，再让 C++ 输出对比。不要靠"读代码觉得对"。

## 二、C/C++ TUI 选型

### 2.1 先看清楚对手有多大

pi 的 TUI 是**自研终端框架**，不是套库：

- `tui/` 20,062 行：终端能力探测、差分渲染、alt-screen、组件（box/stack/scroll/input/editor/markdown/image）、模糊搜索、kill-ring、撤销栈、鼠标区域、oklab 色彩、六种图片协议。
- `modes/interactive/` 22,697 行：聊天视口、7,302 行的主交互循环、会话树选择器、模型/设置/配置选择器、主题、分享。
- 依赖只有 3 个（`get-east-asian-width`、`marked`、`marked-cjk-friendly`）——说明几乎全部自己写。

**合计约 4.3 万行 TS。C++ 重写对标版本 ≥ 5 万行，8-12 周。不建议。**

### 2.2 候选库对比

| 库 | 语言 | 许可证 | 模型 | 强项 | 弱项 | 适合 |
|---|---|---|---|---|---|---|
| **FTXUI** | C++20 | MIT | 组件式 / 函数式（类 React） | 上手快、组件全（Menu/Input/Table/Scrollable）、跨平台、可编 WASM | 大列表性能一般、CJK 宽度需验证 | **首选**，聊天式界面 |
| **notcurses** | C | Apache-2.0 | 直接绘图 + 少量 widget | 性能最强、真彩、图片/视频、宽字符处理好 | API 复杂、C 风格、学习曲线陡 | 需要图片/高性能 |
| **termbox2** | C | MIT | 单元格缓冲，单头文件 | 极轻、可控、无依赖 | 只有底层，组件全要自己写 | 想完全自研 |
| **ncurses** | C | X11/MIT 式 | 窗口/面板 | 系统自带、资料多 | 老、API 冗长、Unicode 麻烦 | 不推荐新项目 |
| **ImTui** | C++ | MIT | 把 Dear ImGui 画到终端 | 复用 ImGui 生态 | 项目活跃度低、体验偏 GUI | 已有 ImGui 代码 |
| **replxx** | C++17 | BSD-3 | 行编辑器 | 多行、补全、高亮、历史、跨平台 | 不是全屏框架 | **M0 最佳** |
| **linenoise** | C | BSD-2 | 极简行编辑 | 单文件、几百行 | 功能少 | 极简场景 |
| **md4c** | C | MIT | Markdown 解析 | CommonMark 合规、快、SAX 风格 | 只管解析 | 配合 FTXUI 渲染 |
| **CLI11** | C++11 | BSD-3 | 参数解析 | 成熟 | 非 TUI | 必选配套 |

当前机器：`ncursesw` 与 `readline` 已装，FTXUI/notcurses 未装（可用 CMake FetchContent 拉取）。

### 2.3 推荐路线：分两级，别一步到位

**M0：inline 模式（不是全屏）**

用 `replxx` 或自研 ANSI 控制，做一个"底部固定输入 + 上方流式输出"的界面：

```
┌ 终端（正常 scrollback 保留）──────────────┐
│ > 用户输入                                │
│ ← 助手流式输出（markdown 粗渲染）          │
│ [tool] read src/main.cpp ✓                │
│ ──────────────────────────────────────── │
│ ❯ 输入…                         tokens 12k │
└──────────────────────────────────────────┘
```

成本约 **1,000-1,500 行**，体验能到 pi 的 60-70%。关键：保留 scrollback，可以用 `less`/`grep` 回看，比 alt-screen 更适合 agent 场景。

**M1：FTXUI 全屏（可选）**

只做四块：消息滚动区、输入框、状态栏、审批弹窗。成本 **3,000-5,000 行**，2-3 周。跳过：会话树可视化、主题系统、图片、动画。

```cmake
include(FetchContent)
FetchContent_Declare(ftxui
  GIT_REPOSITORY https://<ghproxy>/https://github.com/ArthurSonzogni/FTXUI.git
  GIT_TAG <锁定当前 release tag，勿用 main>)
FetchContent_MakeAvailable(ftxui)
target_link_libraries(pi_tui PRIVATE ftxui::screen ftxui::dom ftxui::component)
```

### 2.4 降低 TUI 开发量的 8 个办法（按收益排序）

1. **把 TUI 做成纯渲染器**：内核只发事件（JSON），TUI 是 `state → view` 的纯函数。这样 TUI 可替换、可测试、可用录制回放，且天然支持未来 Web 前端。这是最大的一笔架构红利。
2. **不做 alt-screen 全屏**：用 inline + 光标区控制，省掉差分渲染、滚动视口、鼠标区域、resize 重排等 70% 的复杂度。
3. **输入用 replxx**：多行编辑、历史、补全、高亮现成，避免重写 pi 的 `editor-component`（数千行）。
4. **Markdown 用 md4c**：只渲染标题/列表/代码块/粗体，不做完整排版；CJK 换行单独用简单规则。
5. **砍掉图片与动画**：kitty/iTerm2/sixel 协议、3D easter egg、loader 动画全部 M2 再说。
6. **低频界面命令行化**：`pi sessions`、`pi models`、`pi config` 用子命令 + 简单列表，不做花哨选择器（pi 光选择器就 3,000+ 行）。
7. **固定主题**：两套 256 色主题，不做 oklab 调色与系统主题检测。
8. **用 tmux 做集成测试**：`tmux send-keys` + `capture-pane` 做屏幕断言，不追求像素级对拍，只断言关键文本与顺序。

### 2.5 三条"绕开 TUI"的替代路线

| 路线 | 做法 | 开发量 | 代价 |
|---|---|---|---|
| **A. RPC + 现成前端** | C++ 内核实现 `--mode rpc`，直接复用 pi 的 TUI/其他客户端 | ≈0 | 仍需 Node 跑前端，不符合"单二进制" |
| **B. 浏览器当 UI** | C++ 内置 HTTP + 静态页面（SSE/WS），浏览器/手机访问 | TUI 的 40% | 不是终端；但远程/多端体验好 |
| **C. tmux 封装** | 多窗格：左对话、右日志、下输入，用 shell 脚本拼 | ≈0 | 交互原始，适合自用 |

如果目标是"快速有一个能用的 Agent"，**A 最快**；如果目标是"纯 C++ 单二进制"，**M0 inline 是性价比最高**。

## 三、中文/宽字符：必须单独立项验证

这是 C++ TUI 最容易翻车的地方：

- 宽度计算：`wcwidth` 对 emoji/组合字符不可靠，建议引入 `utf8proc`（MIT）或移植 pi 用的 east-asian-width 表。
- 换行：CJK 没有空格，按空格断词会断错；需要按字素簇（grapheme cluster）断行。
- 对齐：表格/边框在有中文时会错位，必须用"显示宽度"而非字节数/码点数。
- 测试集：`中文`、`日本語`、`한국어`、`emoji 👨‍👩‍👧‍👦`、`组合字符 é`、`全角标点，。！`。

**建议**：M0 就把"显示宽度"抽象成一个函数并写 20 条单测，别等到 UI 做完了再返工。

## 四、修正后的工期

| 阶段 | 内容 | 工期 |
|---|---|---|
| 移植内核 | agent/session/tools/compaction/openai+anthropic/print/json | 4-6 周 |
| RPC | 协议 + 对拍 | 3-5 天 |
| M0 inline UI | replxx + 流式渲染 + 状态栏 | 1 周 |
| **M0 合计** | 可用、可脚本化、无全屏 | **6-8 周** |
| M1 全屏 | FTXUI 四块界面 | 2-3 周 |
| 对标 pi TUI | 4.3 万行级 | 8-12 周（不建议） |

## 五、结论

1. **直接移植成立**，范围锁在 2.2-2.5 万行 TS（agent / session / tools / compaction / 2 家 provider / rpc），4-6 周。
2. **TUI 不移植**。pi 的 TUI 是 4.3 万行自研框架，重写对标版是另一个项目。
3. **M0 用 replxx inline UI**（1-1.5k 行），M1 再上 FTXUI（3-5k 行）。
4. **架构上把 UI 做成纯渲染器**，这是唯一能让"以后换 TUI/Web/远程"不返工的做法。
5. 中文宽度与换行要提前做，不要留到最后。
