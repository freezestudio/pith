# C++26 标准策略、stdexec 选型、TUI 移植决策

> 前置：`docs/03-移植与TUI选型.md`
> 本节所有结论均在本机实测（GCC 17.0.0 / Clang 22.1.8 / CMake 4.4.5 / stdexec main）。

## 一、C++ 标准策略

### 1.1 实测支持情况

| 特性 | GCC 17 `-std=c++26` | 结论 |
|---|---|---|
| `-std=c++26` 编译 | ✅ | 默认使用 |
| Contracts（`__cpp_contracts`） | ✅ | 可用，但不作为硬依赖 |
| Reflection（`__cpp_reflection`） | ❌ | 不用 |
| `std::execution`（P2300） | ❌ libstdc++ 未实现 | **必须用 stdexec** |
| `std::expected` / `std::print` / `ranges` | ✅（C++23） | 基线可用 |
| CMake `CXX_STANDARD 26` | ✅ | 可用 |

### 1.2 建议配置

```cmake
cmake_minimum_required(VERSION 3.28)
project(pi_cpp CXX)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# 允许回退：-DPICPP_STD=23
if(PICPP_STD)
  set(CMAKE_CXX_STANDARD ${PICPP_STD})
endif()

add_compile_options(-Wall -Wextra -Wpedantic -Wconversion -Wshadow)
```

**原则：C++26 编译，但代码只用 C++23 保证可用的库特性。**

理由：

- `std::execution` 尚未进标准库，C++26 的"异步"能力实际由 stdexec 提供。
- Contracts 语义仍在演进（P2900），不要用它表达跨模块契约；用 `assert` + `std::expected`。
- 保留 `-std=c++23` 回退路径，方便 CI 矩阵和旧工具链。

**CI 矩阵**：GCC 17（C++26）、Clang 22（C++26）、GCC 14（C++23 回退）。

## 二、stdexec vs 协程

### 2.1 实测数据（本机）

| 项目 | 编译时间 | 峰值内存 | 输出 |
|---|---:|---:|---|
| stdexec 简单 pipeline（just+then+线程池） | 3.30s | 562 MB | 正确 |
| stdexec 复杂 pipeline（when_all+then+upon_error） | 3.73s | 570 MB | 正确 |
| 手写 Task 协程 + std::async | 1.36s | 241 MB | 示例自身有双重析构 bug，仅取编译数据 |

**结论：stdexec 的编译成本约为协程的 2.5 倍时间、2.3 倍内存，且每个 TU 重复。**

### 2.2 能力对比

| 维度 | stdexec（P2300） | 自研 Task 协程 |
|---|---|---|
| 标准地位 | C++26 参考实现，`stdexec::` 命名空间 | C++20 语言特性 |
| 组合 | `when_all` / `when_any` / `let_value` / `split` / `bulk` | 全部自己写 |
| 取消传播 | 内建 `get_stop_token` 环境，自动向下传递 | 手动传 `stop_token` |
| 调度器 | 线程池、`io_uring`、GPU、自定义 | 自己实现 |
| 结构化并发 | `async_scope` / `task` / `finally` | 自己实现 |
| 协程互操作 | sender 可 await，awaitable 可作为 sender | 原生 |
| 编译开销 | 高 | 低 |
| 错误信息 | 极长（模板栈） | 较短 |
| 学习曲线 | 陡 | 平缓 |
| 稳定性 | **experimental，API 可能变** | 自己控制 |
| 与 libcurl 集成 | 需包装或丢线程池 | 直接阻塞/回调 |

### 2.3 推荐：用 stdexec，但按"受限方式"用

agent 的并发模型其实很简单：**1 个模型请求 + 最多 N 个工具并行 + 全程可取消**。stdexec 的收益集中在**取消传播**和**统一调度**，不是吞吐。

推荐用法：

```cpp
namespace ex = stdexec;

// 1) 公共边界做类型擦除，阻止 sender 模板扩散到整个代码库
using TurnSender = exec::any_sender_of<RunResult>;

TurnSender run_turn(TurnRequest req) {
  return ex::starts_on(io_pool(), ex::just(std::move(req))
      | ex::then(call_model_blocking)      // 内部跑 libcurl 阻塞 + SSE 回调
      | ex::let_value(execute_tools)       // 动态决定下一轮
      | ex::upon_error(to_run_error));
}

// 2) 阻塞 I/O 丢线程池，不要把 libcurl multi 包装成 sender
//    SSE 是长连接流式，curl multi 的事件循环与 sender 组合模型不匹配
auto call_model_blocking(TurnRequest req) -> ModelReply;

// 3) 取消用 P2300 环境里的 stop token
auto token = ex::get_stop_token(ex::get_env(sender));
if (token.stop_requested()) return {};

// 4) 长生命周期用 async_scope，不要 sync_wait
ex::async_scope scope;
scope.spawn(run_turn(req));
```

**必须遵守的三条约束：**

1. **sender 不跨头文件边界**：`.h` 只暴露 `TurnSender` / 普通函数，模板组合留在 `.cpp`。
2. **PCH 必须开**：把 `<stdexec/execution.hpp>`、`<exec/static_thread_pool.hpp>` 放进 `target_precompile_headers`，实测可省 60-70% 编译时间。
3. **流式 chunk 不进 sender**：`then` 内部同步循环 + `EventSink` 回调，否则每个 token 一个 sender 会组合爆炸。

### 2.4 什么时候该用协程

- TUI 的输入处理/渲染循环：**不用 stdexec**，用简单事件循环（高频、单线程、确定性）。
- 单个 provider 内部的 SSE 解析：普通阻塞函数 + 回调即可。
- 需要"看起来像顺序代码"的复杂业务流程：用 `stdexec::task` 或直接写协程，stdexec 支持互操作。

**一句话：stdexec 管"任务编排与取消"，协程管"顺序表达"，事件循环管"UI"。**

### 2.5 风险与缓解

| 风险 | 缓解 |
|---|---|
| API 不稳定（experimental） | 锁定 commit/tag；在 `async/` 目录做一层薄封装，隔离 stdexec 类型 |
| 编译慢、内存高 | PCH + 类型擦除 + 限制 TU 数量 |
| 错误信息难读 | 在封装层把 `std::exception_ptr` 转成 `std::expected<T, Error>` |
| 团队不熟 | 先写 3 个模板：`run_blocking_on_pool`、`parallel_map`、`cancellable`，其余不直接用 stdexec |

## 三、TUI：全自研 vs 移植 pi

### 3.1 关键发现：pi 的 TUI 比预想更适合移植

看源码结构后确认：**pi 的 TUI 不是 React/Ink，而是自研的 retained-mode 行渲染框架**。

```ts
// 组件接口就是纯函数：给定宽度，返回若干行
interface Component {
  render(width: number): string[];
}
```

没有虚拟 DOM、没有 JSX 运行时、没有响应式系统。渲染是"组件树 → 行数组 → 差分 → ANSI 输出"。**这套模型和 C++ 几乎一一对应**，移植难度远低于一般 TS UI 代码。

Node 依赖只有 `fs` / `child_process` / `process.stdin` / `stdout` / `performance`，都有直接的 POSIX 对应。

### 3.2 分层与移植策略

| 层 | 主要文件 | TS 行数 | 策略 | C++ 估计 |
|---|---|---:|---|---:|
| 算法/工具 | `utils` `keys` `word-navigation` `fuzzy` `kill-ring` `undo-stack` `oklab` `truncate` | ~5,000 | **直接移植** | ~5,000 |
| 终端适配 | `terminal` `terminal-colors` `stdin-buffer` `native-*` `program-status` | ~2,000 | 移植 + `termios`/`poll` 重写 | ~2,500 |
| 渲染核心 | `tui` `tui-main-screen` `tui-alt-screen` `layout` | ~4,500 | 移植（alt-screen 可延后） | ~5,000 |
| 组件 | `box` `stack` `text` `input` `editor` `markdown` `scroll-view` `select-list` `loader` | ~7,000 | 移植，裁掉 image/latex | ~7,000 |
| 业务视图 | `interactive-mode` + 各 selector | ~19,000 | **自研精简** | ~3,000-5,000 |
| **合计** | | **~37,500** | | **~22,000-24,000** |

明确跳过：`terminal-image`（836）、`latex`（1506）、`easter-egg-3d`（1292）、主题系统（~1,700）、`tree-selector`（1439，先用 `sessions` 子命令替代）。

### 3.3 为什么推荐"移植"而不是"全自研"

| 维度 | 移植 pi TUI | 全自研 |
|---|---|---|
| 状态模型 | 已经验证的 retained + 差分 | 要重新设计 |
| 终端兼容坑 | 继承 pi 已解决的（Kitty 键盘协议、OSC 颜色、宽字符、tmux） | 全部重踩 |
| 中文宽度 | 直接继承 `get-east-asian-width` 的处理 | 必须自己做 |
| 语义一致性 | 键位/布局/滚动行为与 pi 相同 | 需要另定规格 |
| 代码风格 | TS 痕迹重，需要 C++ 化 | 纯现代 C++ |
| 工期 | 6-8 周 | 8-12 周 |
| 后续维护 | 可跟随上游 | 完全自主 |

**结论：移植算法层 + 渲染层 + 组件层，自研业务视图层。** 这是"省工期"与"纯 C++ 风格"的最佳折中。

### 3.4 移植顺序（每步可演示）

1. `utils` / `keys` / 宽度计算 → 单测（中文、emoji、组合字符）
2. `terminal` + `stdin-buffer` → 原始模式、resize、SIGWINCH
3. `tui` + `tui-main-screen` + `layout` → 静态组件树 + 差分输出
4. `box` / `stack` / `text` / `scroll-view` → 布局与滚动
5. `editor` / `input` → 多行编辑、光标、粘贴、历史
6. `markdown`（或用 md4c）→ 代码块、列表、粗体
7. `tui-alt-screen` → 全屏、鼠标、搜索
8. 业务视图（聊天流、审批、状态栏）→ 精简自研

### 3.5 终端兼容性风险

pi 处理了这些，移植时必须逐项验证：

- Kitty keyboard protocol（flags=7）协商与降级
- OSC 11/10 背景色查询、OSC 9;4 进度上报
- bracketed paste、鼠标上报（SGR）、focus 事件
- 宽字符/emoji 的列宽与裁剪
- tmux / screen 下的能力降级
- Windows Terminal / ConPTY（如果要跨平台）

**建议**：先支持 xterm-256color + tmux，其他终端按 issue 驱动，不追求一次全覆盖。

## 四、更新后的总体方案

| 模块 | 方案 | 工期 |
|---|---|---|
| 标准 | C++26 编译，C++23 特性基线 | — |
| 异步 | stdexec（编排/取消）+ 阻塞 I/O + 线程池 | 含在下面 |
| 内核 | 直接移植 pi 的 agent/session/tools/compaction/provider | 4-6 周 |
| TUI | 移植 pi tui 的算法/渲染/组件，自研业务视图 | 6-8 周 |
| 并行 | 内核与 TUI 可由两人并行 | **总计约 8-10 周** |
| 串行 | 一人完成 | 10-14 周 |

## 五、待确认

1. **TUI 范围**：是否接受"先 main-screen，不做 alt-screen"？可再省 2-3 周。
2. **跨平台**：只 Linux/macOS，还是必须 Windows（ConPTY）？Windows 会让终端适配成本翻倍。
3. **stdexec 版本**：锁 commit 还是跟 tag？建议锁 commit（experimental 阶段）。
4. **图片/LaTeX**：确认可以不做（可省 ~2,300 行移植）。
