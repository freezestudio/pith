# pith

pi（https://pi.dev）核心功能的 C++ 移植版。可执行文件名为 `pith`，避免与原生
`pi` 命令冲突；会话格式仍与 pi 兼容。保留上游 MIT 声明，见 `NOTICE`。

## 状态

主干已可构建、测试与发布（当前 `0.1.16`，30 个 CTest），已实现：

- [x] CMake + C++26 + stdexec（锁 commit）
- [x] stdexec 薄封装（线程池 / sender / parallel_map）
- [x] SSE 增量解析（含单测）
- [x] UTF-8 显示宽度（CJK / emoji / 组合字符，含单测）
- [x] 会话树（JSONL v3，读写/分支/逐字节兼容；`--session <id>`、`--fork`、`/tree` 分支切换与 summary）
- [x] 会话命名与 `--session-id`（session_info、TUI `/name`、RPC `set_session_name`）
- [x] agent loop（多轮工具闭环、只读工具并行执行、工具权限/交互批准、workspace 沙箱、steering/follow-up/abort、嵌套工具调用与 `nestedCalls` 记录，含单测与真实端到端）
- [x] provider（OpenAI 兼容 + Anthropic + Responses + Gemini + Azure + Bedrock，含重试）
- [x] 上下文（默认 system prompt、AGENTS.md/CLAUDE.md、system/model/thinking 转录条目）
- [x] 长会话（token 估算、自动/手动 compaction、溢出/长度恢复、provider 重试）
- [x] 模型注册表（models.json、`--provider/--model/--models/--list-models`、TUI `/model` 与 Ctrl+P、RPC `set_model` 热切换、按单价统计成本与 cache 命中率、prompt cache + 空闲预热、`thinkingLevelMap`/`compat`/`!command`、从 pi 目录生成的内置模型目录）
- [x] Skills 与 prompt templates（发现、system prompt、`/skill:name` 与模板展开；支持 `.pith` 与 Agent Skills 的 `~/.agents/skills`、项目 `.agents/skills`）
- [x] MCP stdio / streamable HTTP（tools + resources + prompts，`mcp__server__tool` 与 `/mcp__server__prompt`；`pith mcp list/tools/resources/call/add/remove`；MCP 工具默认 deferred，由 `tool_search` 按需加载）
- [x] 工具七件套（read/write/edit/bash/grep/find/ls，含单测与真实闭环；只读工具按批并行、edit 模糊匹配与 diff details、bash 流式输出）
- [x] 工具白/黑名单（`--tools` / `--exclude-tools` / `--no-tools` / `--no-builtin-tools`）
- [x] settings / project trust（`~/.pith`/`.pith` 独立目录、`--compat-pi`/只读继承、`pith migrate`、settings.json 默认模型/thinking/toolExecution/cache/permissions/sandbox、trust.json、`--approve`、`/trust`）
- [x] JSON 扩展（自定义工具、斜杠命令、before/after tool hooks、trust 门控）
- [x] 插件 SDK（稳定 C ABI + 进程外 JSONL 宿主 + dlopen 进程内插件，`--plugin` / `--no-plugins` / `pith plugin list/add/remove/keygen/sign/trust`，Ed25519 签名 + 信任库，未签名 native 插件默认拒绝；`session_before_*` 可取消/改写、`before_provider_request` 可改写请求、`after_provider_response` 观察状态/响应头、`provider_stream_event` 观察流式增量（单插件预算）、`context` 改写消息、`resources_discover` 提供 skills/prompts/themes、`model_select` 通知、`session_shutdown` 通知、`--plugin-debug` 钩子诊断、`pith plugin doctor` 体检、TUI `/plugins` 面板（签名与最近钩子），含 fake 插件测试）
- [x] 图片输入（CLI `@image`、TUI `/image`、read 图片、vision provider image block，含单测与真实编码验证）
- [x] TUI 主题（内置 dark/light、JSON 主题、`--theme/--use-theme`、settings/trust）
- [x] 环境体检：`pith doctor [--json] [--strict] [--fix]`（路径/设置/信任/凭据/模型/MCP/插件/资源），默认只读，`--fix` 创建缺失目录，`--fix --init-settings` 可写最小默认 settings 模板，`--fix-all` 一次修复目录与损坏的 settings/信任库（保留 `.bak-*`）
- [x] auth.json 与 `pith auth list/check/login/refresh/logout`（GitHub Copilot 设备码、Anthropic 浏览器 PKCE + OAuth 自动刷新）
- [x] CLI（print / json、`@file`、会话续写、`-r` 会话选择器、SIGINT 中止）
- [x] CLI / RPC 导出（`--export`、RPC `export_html`，自包含 HTML）
- [x] RPC 模式（JSONL stdio，prompt/steer/abort/会话切换/fork/clone/bash/export/模型与 thinking 控制/自动重试，含单测与真实冒烟）
- [x] JSON/RPC 事件与 pi 对拍：`session`/`turn_end`/`agent_settled`、`assistantMessageEvent`、toolResult 消息事件；golden 回归见 `docs/31`
- [x] TUI（默认 fullscreen，可 `--tui-mode regular`：原生 pi 风格状态栏、`/`/`@` 补全、`!bash`、多行输入与 bracketed paste、CSI-u/modifyOtherKeys、follow-up/dequeue、undo/yank、全局工具折叠（含流式 bash）与工具块点击、全屏翻页/顶底/用户消息跳转与滚动条、鼠标拖选复制、model/session/tree 选择器过滤与树折叠/过滤/标签、`/settings`/`/scoped-models`/`/reload`、`/bug`/`/share`、`Ctrl-V` 剪贴板与拖放图片、regular 内联图片预览、工具渲染、Markdown（表格/嵌套列表/代码着色）、会话切换、fullscreen 鼠标滚轮/点击、运行中 steering、组件树 footer、transcript 搜索、keybindings、外部编辑器、assistant 文本复制、`/export`，含单测与真实终端冒烟）
- [x] Windows/MSVC（S0/P0）：MSVC 19.43+ 构建、`wmain` UTF-8 参数、中文路径、`ChildProcess`/Job Object、Winsock 回调、`LoadLibraryExW` 原生插件、Win32 剪贴板、PowerShell 默认 shell、AppContainer 工作区沙箱（bash + 插件）；实机 30/30 CTest 通过

## 依赖

| 依赖 | 版本 | 来源 |
|---|---|---|
| C++ 编译器 | GCC 14+ / Clang 17+ | 系统 |
| CMake | 3.28+ | 系统 |
| libcurl | 8.x | 系统 `libcurl4-openssl-dev` |
| nlohmann/json | 3.11+ | 系统 `nlohmann-json3-dev` |
| stdexec | commit `8b2019b` | FetchContent 或本地目录 |
| libpng + libjpeg（可选） | 1.6+ / 8+ | 系统开发包；启用图片缩放 |

CMake 在配置阶段会校验编译器（GCC 14+/Clang 17+）、libcurl 8+ 与
nlohmann/json 3.11+；版本不足会给出明确的 `FATAL_ERROR`，不会进入构建。

## 默认目录

pith 默认使用 `~/.pith` 与项目 `.pith/`，不会读写 pi 的 `~/.pi/agent`。
`--compat-pi` 可完整复用 pi 路径，`--inherit-pi-resources` 只读继承
skills/prompts/themes/keybindings，`pith migrate --from-pi` 可迁移历史配置。

## 构建

构建目录约定：本地开发统一使用 `build/`；`build-*/` 仅用于临时验证
（CI / 基准 / golden），已被 `.gitignore` 忽略，可随时删除。复用已有目录前
先确认 `CMakeCache.txt` 中的 `PICPP_STD` 与 `PICPP_STDEXEC_DIR`，避免
C++23/C++26 或 stdexec 路径混淆。

```bash
# 已下载 stdexec 源码时（推荐，避免重复拉取）
cmake -S . -B build \
  -DPICPP_STDEXEC_DIR=/path/to/stdexec \
  -DSTDEXEC_BUILD_EXAMPLES=OFF \
  -DSTDEXEC_BUILD_TESTS=OFF

cmake --build build -j
ctest --test-dir build --output-on-failure
./build/pith --selftest       # 骨架冒烟
./build/pith -p "你好"         # 需要 DEEPSEEK_API_KEY

# 可选：用本机真实 pi 会话做兼容性回归
PITH_PI_SESSION_DIR=~/.pi/agent/sessions ./build/tests/test_session

# 可选：真实 provider 回归（DeepSeek，消耗额度）；Anthropic 子用例需要
# ANTHROPIC_API_KEY（可用 PITH_LIVE_ANTHROPIC_MODEL 覆盖模型），否则自动跳过
PITH_LIVE_TESTS=1 DEEPSEEK_API_KEY=... ./build/tests/test_provider
PITH_LIVE_TESTS=1 DEEPSEEK_API_KEY=... ./build/tests/test_agent
PITH_LIVE_TESTS=1 DEEPSEEK_API_KEY=... ./build/tests/test_tool

# 完整 CI：C++26 + C++23 双标准构建、ctest 与 selftest
./scripts/ci.sh
PICPP_CI_STDS=23 ./scripts/ci.sh            # 只跑 C++23
PICPP_WERROR=1 ./scripts/ci.sh              # 告警视为错误
PICPP_CI_SANITIZE=1 ./scripts/ci.sh         # ASan + UBSan（建议只跑 C++23）
PICPP_STDEXEC_DIR=/path/to/stdexec ./scripts/ci.sh

# 版本元数据与安装/导出冒烟
./scripts/check_release_meta.sh
./scripts/check_install.sh build

# 插件 UI 的 TUI 端到端冒烟（需要 tmux + python3）
./scripts/smoke_plugin_ui_tmux.sh

# JSON/RPC 事件 golden 回归（见 docs/31）
ctest --test-dir build -R golden --output-on-failure

# 核心性能基准（非 CI 门禁，见 docs/30）
PICPP_STDEXEC_DIR=/path/to/stdexec ./scripts/bench.sh
./scripts/bench.sh --check   # 与 bench/baseline.json 比较（默认仅告警）
```

### Windows（MSVC）

需要 VS 2022 17.13+（MSVC 19.43+）、CMake 3.30+、vcpkg。依赖
`curl`、`nlohmann-json`、`libpng`、`libjpeg-turbo`（x64-windows 三元组）：

```powershell
vcpkg install curl nlohmann-json libpng libjpeg-turbo --triplet x64-windows
$env:VCPKG_ROOT = "C:/Users/<you>/vcpkg"
cmake --preset windows-msvc
cmake --build --preset windows-msvc
# 可选：ARM64 交叉编译校验（需要 arm64-windows 依赖）
# cmake --preset windows-msvc-arm64 && cmake --build --preset windows-msvc-arm64
ctest --preset windows-msvc
.\build-win\RelWithDebInfo\pith.exe --selftest

# 可选：ConPTY 下的 TUI 冒烟（需要 python + pywinpty）
python -m pip install --user pywinpty
python scripts/smoke_tui_windows.py
python scripts/smoke_tui_windows.py --tui-mode regular

# 可选：CLI / RPC 冒烟（本地假 OpenAI SSE server）
python scripts/smoke_cli.py
python scripts/smoke_rpc.py

# 安装到 %LOCALAPPDATA%\pith\bin（不修改 PATH）
.\install.ps1

# 打包 Windows release（exe + DLL + PDB + README/NOTICE + SBOM + sha256）
.\scripts\release_windows.ps1
# 可选 Authenticode 签名
.\scripts\release_windows.ps1 -SignPfx cert.pfx -SignPassword secret
```

Windows 当前行为：默认 shell 优先 `pwsh`、其次 `powershell`、最后 `cmd`；
工具输出统一 LF；`workspace` 沙箱在 Windows 使用 AppContainer（bash 走
cmd shell，工作区外写入由 OS 拒绝，插件宿主同样受限），`doctor` 会显示
后端；剪贴板走 Win32（PNG 与 CF_DIB/CF_DIBV5 都会转成 PNG）；测试里的本地
HTTP/socket server 已统一走 `platform::LoopbackListener`，Windows 与 Linux
跑同一套；ConPTY TUI 冒烟（首屏/键入/粘贴/鼠标/缩放/退出）与真实 RPC 进程冒烟
（SSE + JSONL + bash）、print/json/doctor 冒烟与 fullscreen/regular 两种 TUI
模式均已通过；
`doctor` 在 workspace 沙箱不可用时明确告警。
可选 `PITH_AUTH_DPAPI=1` 用 Windows DPAPI 加密 `auth.json`（默认仍为 pi
兼容明文）。沙箱运维可用 `pith sandbox status` / `cleanup` / `revoke <path>`，
`pith sandbox exec <command>` 可在当前工作区的沙箱内执行命令做兼容性验证；
用户目录下的工具可用 `PITH_SANDBOX_READ_PATHS`（`;` 分隔）追加只读授权，
目录会自动加入沙箱内 PATH。

发布产物（Linux 静态 libstdc++/libgcc，macOS 用系统 libc++；libcurl 仍动态）：

```bash
PICPP_STDEXEC_DIR=/path/to/stdexec ./scripts/release.sh
# 输出 dist/pith-<version>-<os>-<arch>.tar.gz (+ .sha256)
# macOS 同样可用：产物名为 pith-<version>-darwin-<arch>.tar.gz，
# 缺少 sha256sum 时自动回退到 shasum -a 256。

./scripts/install.sh                 # 安装到 ~/.local/bin
./scripts/install.sh --uninstall
```

变更记录见 `CHANGELOG.md`（当前 `0.1.16`）。打 tag 触发 Gitea Actions 发布
（`.gitea/workflows/release.yml`，Release notes 取 `CHANGELOG.md` 对应版本小节）：

```bash
git tag -a v0.1.16 -m "pith 0.1.16"
git push origin v0.1.16
```

macOS 产物由手动 workflow `.gitea/workflows/release-macos.yml` 生成：在 Gitea
Actions 中选择对应 `v*` tag 触发；配置 `RELEASE_TOKEN` 后会自动挂到同一
Gitea Release 并做资产自检，未配置时仍以 workflow artifact 形式上传。

Windows 产物由 GitHub Actions 生成：`windows-ci.yml` 跑 PR 编译/测试/冒烟，
`release-windows.yml` 在 `v*` tag 时打包 zip + sha256 并上传 artifact，再由
Gitea 侧 `release_ops.sh upload` 或手动挂到 Release；签名仍由 `pith sign` 完成。

工作流在标签 runner 上构建，创建 Gitea Release 并上传 tar.gz + sha256 +
`.sig.json` + `build-info.json` + `*.cdx.json`（CycloneDX SBOM，含依赖关系图，
依赖元数据由 CMake configure 生成）；需要 secret `RELEASE_TOKEN`（`write:repository`）与
`RELEASE_SIGNING_SEED`（base64 32 字节 Ed25519 种子）；缺少签名种子时
workflow 直接失败，避免发布后自检找不到 `.sig.json`。版本只在
`CMakeLists.txt` 的 `project(VERSION)` 维护，`--version` 由 CMake 注入。

发布运维（自检失败/误发时）：

```bash
./scripts/release_ops.sh list
./scripts/release_ops.sh upload <tag> dist --replace   # 重传资产
./scripts/release_ops.sh rebuild <tag>                # 重跑 release workflow
./scripts/release_ops.sh delete <tag> --yes [--purge-tag]
```

验证发布产物：

```bash
pith plugin trust release/pith-release.pub --key-id pith-release-2026
pith verify pith-0.1.16-linux-x86_64.tar.gz \
  --sig pith-0.1.16-linux-x86_64.tar.gz.sig.json --key-id pith-release-2026
```

CLI 用法详见 `docs/10-cli模块.md`：`-p`、`--mode json`、`-c`、`--session`。
RPC 协议详见 `docs/11-rpc模块.md`：`--mode rpc`。
TUI 详见 `docs/12-tui模块.md`：`--mode tui`（无 prompt 的终端默认进入）。
上下文与提示词详见 `docs/14-context模块.md`。
长会话与重试详见 `docs/15-compaction模块.md`。
模型与资源详见 `docs/16-models与资源.md`。
MCP 详见 `docs/17-mcp模块.md`。
扩展详见 `docs/18-extensions模块.md`。
主题详见 `docs/19-theme模块.md`。
凭据与 OAuth 详见 `docs/20-auth模块.md`。
权限策略与批准详见 `docs/21-权限与批准.md`。
工作区沙箱详见 `docs/22-沙箱.md`。
路径、pi 兼容与迁移详见 `docs/23-路径与迁移.md`。
与 pi 1.6.0 的代码级对照、P0 问题清单与下一阶段路线见
`docs/32-与pi-1.6.0对比与下一阶段方案.md`；历史对照见
`docs/13-与pi对照与开发路线图.md`。
项目全景、架构、进度与风险清单见 `docs/33-项目全景与风险评估.md`；
发布前置检查、真机矩阵与回退流程见 `docs/34-发布检查清单.md`。
pi 1.7.0 增量、0.1.16 现状与后续候选见
`docs/35-pi-1.7.0对比与现状.md`。
Linux/macOS/Windows 跨平台评估、分层平台抽象与迁移路线见
`docs/36-跨平台兼容方案.md`；Windows 沙箱 P2 评估见
`docs/37-Windows沙箱评估.md`。
历史体检基线（0.1.11，M12–M16 规划）见 `docs/25-现状体检与下一阶段路线图.md`；
TUI 交互对齐与 `tool_search` 设计见 `docs/24-TUI交互对齐方案.md`、
`docs/26-工具暴露与tool_search设计.md`。
模块化、现代 C++ 与插件化重构方案见 `docs/27-重构与现代C++方案.md`。
插件 C ABI 与清单协议见 `docs/28-插件SDK-v1.md`。
JSON/RPC 字段对拍与 golden 见 `docs/31-JSON与RPC对拍.md`。
Python RPC SDK 见 `sdk/python/README.md`。

`cmake/Dependencies.cmake` 默认通过 `PICPP_GITHUB_MIRROR` 走镜像拉取 stdexec。
置空可直连：`-DPICPP_GITHUB_MIRROR=`。

回退到 C++23：`cmake -S . -B build -DPICPP_STD=23 ...`

## 目录

```
src/
├── base/      基础库：JSON、SSE、UTF-8、图片、glob、加密、特性宏
├── async/     stdexec 封装（唯一允许直接使用 stdexec 的地方）
├── config/    运行配置：Options、路径、工具过滤、@file 展开
├── auth/      凭据存储、OAuth 设备码/PKCE 与刷新
├── tool_api/  Tool 接口 / ToolRegistry / sandbox 声明（不依赖业务模块）
├── session/   JSONL 会话树
├── provider/  OpenAI / Anthropic / Google / Azure / Bedrock 等适配
├── tool/      内置工具实现（read/write/edit/bash/grep/find/ls/tool_search）
├── context/   system prompt、AGENTS.md、compaction、settings
├── agent/     agent loop、权限、事件
├── mcp/       MCP 客户端
├── extension/ JSON 扩展与 hooks
├── plugin/    插件 SDK：进程外 JSONL 宿主、native dlopen、签名与信任库
├── frontend/  TUI 前端（app/键鼠/渲染/插件面板），与 tui/ 终端框架分离
├── runtime/   组合根（provider/session/tools/agent 装配）
├── rpc/       JSONL stdio
├── tui/       移植自 pi 的终端框架
└── cli/       print / json / tui / rpc 入口与子命令
```

CMake 模块（Phase 2）：

```
pith_base
 ├── pith_async
 ├── pith_session
 ├── pith_config ──────────────┐
 ├── pith_protocol ── pith_auth
 │      └── pith_provider
 ├── pith_tool_api ── pith_tools ── pith_plugin
 ├── pith_context
 ├── pith_agent
 ├── pith_mcp
 ├── pith_extension
 ├── pith_runtime
 ├── pith_rpc
 ├── pith_tui
 ├── pith_frontend_tui
 └── pith_cli ── pith（可执行文件）
```

- 低层模块由 `scripts/check_boundaries.sh` 检查，CI 会执行。
- `pith_base`、`pith_tool_api`、`pith_tools` 与 `pith_plugin` 支持
  `cmake --install` 与 `find_package(pith)`。

## 约束

- `stdexec` 类型不跨头文件边界；业务层用普通类型或 `exec::any_sender_of`。
- TUI 渲染循环不使用 stdexec。
- `base` / `async` / `tool_api` 不允许 include 上层业务模块。
- 所有外部输入（模型输出、MCP、文件）按不可信处理。
- 工具执行默认沙箱化（后续接入 landlock/seccomp）。
