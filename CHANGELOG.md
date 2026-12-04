# Changelog

## 未发布

### 终端协议

- TUI 支持 OSC 7501 程序状态（`PITH_PROGRAM_STATUS=1`）：agent 运行/压缩为
  `working`、插件 UI 为 `blocked`、完成/失败为 `done`/`error`、取消为 `idle`。
- TUI 支持 OSC 7577 程序恢复：终端设置 `OSC7577_TOKEN` 时报告会话恢复命令，
  新会话无消息或用户主动退出时清除；信号退出保留记录。命令包含
  `--session`、非默认目录与限制/资源 flags，超过协议长度上限时改为 clear。

### 工程化与风险收口

- macOS 发布 workflow 配置 `RELEASE_TOKEN` 时自动创建/复用 Gitea Release，
  上传 tar.gz/sha256/签名/build-info/SBOM，并校验资产齐全；未配置时仍保留
  workflow artifact。
- bench 增加 `--strict` 参数；`bench.yml` 使用 `--check --strict` 与
  `baseline-ci.json` 作为真实门禁，回归不再只告警。
- 新增 `cli::check_subcommand_prefix`：`pith --model x mcp list` 这类“选项在
  子命令之前”的误用会明确报错，不再把子命令静默当成 prompt；
  `-p/--print` 等显式 print 场景不受影响。
- 技能发现上限（深度 8 / 目录 4096 / 技能 512 / 单文件 1 MiB）补 600 个
  skill 的截断回归测试；entry id 补 2000 次追加唯一性与 8 位 hex 格式测试，
  并在源码/文档中说明 pi 兼容约束。
- 修复 macOS 新 SDK（Xcode 27 / SDK 27）下的构建失败：`src/platform/process.cpp`
  不再调用已不导出的 `closefrom`，`environ` 改用 `_NSGetEnviron()`；fd 清理在
  macOS 回退到逐个 close。`ci-macos` 改为每次清空 `build-ci` 后构建，避免复用
  旧对象掩盖平台头文件/API 变化。
- 同步 README、docs/06、docs/10、docs/30、docs/33、docs/34、docs/35 的版本、
  CTest 数、macOS 发布与风险状态；修正重复 include。

## 0.1.16 — 2026-12-04

### 可观测性与 provider 对齐

- `models.json` 加载诊断改为结构化 `ModelDiagnostic`
  （`severity`/`source`/`path`/`message`）；CLI/TUI 仍打印到 stderr，
  RPC `get_state` 新增 `diagnostics` 数组（pith 扩展），不再只能从日志里找
  类型错误。`pith doctor` 复用同一诊断格式。
- Gemini 3+ 工具调用启用 strict：`compat.supportsStrictMode` 对包含
  `gemini-3` 或更高版本（含 `vendor-gemini-4-...` 前缀）的模型默认开启，
  请求体发送 `toolConfig.functionCallingConfig.mode = "VALIDATED"`；
  `models.json` 可显式关闭。同一开关下回放 `functionCall.id`/
  `functionResponse.id`，工具结果里的图片改为 `functionResponse.parts` 的
  `inlineData`，旧模型仍使用文本占位。
- Bedrock Kimi K3/K3.1 与 GLM 5.3 按选择发送
  `additionalModelRequestFields.reasoning_effort`（`off` 发送 `none`），
  修复思考级别被忽略、只能使用模型默认值的问题。
- 解析 `settings.json` 的 `notices` 四键（默认关闭）；
  `notices.compactionCosts` 开启后 TUI 在压缩完成时显示本次成本，
  `notices.cacheMisses` 在同一模型 prompt 规模相近但缓存命中率显著下降时
  提示被重新计费的 token，`notices.cacheWarming` 显示空闲预热请求成本。
- compaction 收集被摘要区间内 `read`/`write`/`edit` 的文件清单，写入摘要
  prompt 的 `# Files Touched` 与 compaction entry 的
  `details.readFiles`/`details.modifiedFiles`。
- MCP HTTP（SSE）改为增量解析：匹配到当前请求的 `result` 后立即停止读取，
  不再等大事件/服务端关闭连接；`post_json_stream_ex` 的 sink 可主动返回
  false 结束传输并按成功处理。
- 新增 `pith update`：只读检查发布源最新版本，支持 Gitea/GitHub release
  JSON 与自定义字段，按平台标签匹配产物并显示 sha256；发布源由 `--url`
  或 `PITH_UPDATE_URL` 提供，不自动下载/替换二进制。
- 修复 GCC 17 下的构建：`platform/dynlib.cpp`、`platform/child_process.cpp`
  改用 `pi::fs::to_utf8`（`path::string()` 在 C++26 已弃用），
  `test_tool` 显式包含 `<unistd.h>`。

### Windows（MSVC）支持：S0/P0

- 新增 `pith_platform` 子系统：`ChildProcess`（POSIX fork/exec/poll 与
  Windows `CreateProcessW` + 匿名管道 + Job Object）、`DynamicLibrary`
  （dlopen / LoadLibraryExW + 受限搜索路径）、`LoopbackListener`（Winsock /
  BSD socket）、`WakeupPipe`/`InputWait`（TUI 事件等待）、剪贴板后端。
- bash 工具、MCP stdio、插件宿主改为 `ChildProcess`；Windows 使用
  `pwsh`/`powershell`/`cmd`，超时与中止走 Job Object 杀整棵进程树；
  `SpawnOptions.env` 支持注入父进程原本不存在的变量（MCP/插件配置）。
- extension 工具与 hooks 不再硬编码 `env ... bash -c`，改用
  `platform::shell_env_prefix` 适配默认 shell。
- `tool/fs` 的受限写入迁到 `platform::write_confined`；Windows 使用
  `weakly_canonical` + 前缀校验（应用层约束，P2 再补受限令牌）。
- 全部 338 处 `path::native()` 迁移到 `pi::fs::to_utf8/to_generic_utf8`；
  工具输出的相对路径统一为 `/`；会话 header 的 cwd 改存 generic 路径。
- Windows 入口改为 `wmain` + `CommandLineToArgvW`，中文用户名、中文参数与
  中文路径已验证；`platform::set_env` 同步 Win32 与 UCRT 环境块。
- 修正 `_isatty` 返回值判断（Windows 返回非零而非固定 1），默认 TUI 现在能
  在 ConPTY 下正确进入；新增 `scripts/smoke_tui_windows.py`，已实测首屏渲染
  与 Ctrl-D 退出。
- Win32 剪贴板图片：优先读注册格式 `PNG`，否则把 `CF_DIB/CF_DIBV5` 补 BMP
  文件头后经 WIC 解码并编码为 PNG；`test_platform` 覆盖 DIB→PNG。
- Windows 无 SIGWINCH：TUI 改为每 250ms 比较终端尺寸并重绘；ConPTY 冒烟
  扩展为键入、bracketed paste、缩放重绘、Ctrl-C 清空与 Ctrl-D 退出。
- 新增 `scripts/smoke_rpc.py`：本地假 OpenAI SSE server + 真实 `pith --mode rpc`
  进程，验证 JSONL 事件与 `get_last_assistant_text`。
- `pith doctor` 新增 `[sandbox]`：Windows `workspace` 模式报告
  `appcontainer`；插件 workspace 暂不支持时明确拒绝。
- 新增 `install.ps1`：把 `pith.exe` 与运行库 DLL 安装到
  `%LOCALAPPDATA%\pith\bin`，支持 `-Uninstall`，不擅自修改 PATH。
- 新增 `scripts/release_windows.ps1`：打包
  `dist/pith-<ver>-windows-x86_64.zip`（exe、DLL、PDB、README/NOTICE）
  并生成 `.sha256`，签名可由 `pith sign` 后续完成。
- 新增 GitHub Actions `windows-ci.yml` / `release-windows.yml` 与本地入口
  `scripts/ci_windows.ps1`：配置、构建、CTest、selftest、RPC/TUI 冒烟全链路。
- 原生插件加载硬化：`DynamicLibrary::load_verified` 把已校验字节写到插件
  同目录随机临时副本（0600）后加载，卸载时删除，消除校验后替换窗口。
- Linux 回归验证：WSL Ubuntu 26.04 + GCC 15 全量构建 30/30 CTest 通过；
  修复 `platform/net.cpp`、`child_process.cpp` 的 `std::nullopt` 条件类型、
  `fsutil.cpp` 缺 `sys/stat.h`、extension 环境变量在 shell 展开时机等问题。
- 新增 `scripts/sbom_windows.ps1`：生成 CycloneDX 1.5 SBOM（含 stdexec、
  nlohmann/json、libcurl、MSVC runtime 与 vcpkg 的 libpng/libjpeg-turbo/zlib）；
  release zip 内含 `pith.cdx.json`，并同步输出 `dist/<name>.cdx.json`。
- `release_windows.ps1` 支持可选 Authenticode 签名
  （`-SignPfx/-SignPassword` 或 `-SignThumbprint`，默认 SHA256 时间戳）；
  发布 workflow 可用 `WINDOWS_CERT_*` secrets 自动签名。
- 新增可选 DPAPI 凭据加密：`PITH_AUTH_DPAPI=1` 时 `auth.json` 写为
  `PITH-DPAPI-1` + base64(CryptProtectData)，读取自动解密；
  默认仍是 pi 兼容明文。
- 插件临时副本清理：`load_verified` 会删除 10 分钟前的
  `.pith-load-*` 残留，异常退出不会永久堆积。
- `pith doctor` 新增 `[shell]`，显示默认命令 shell（Windows 下为
  pwsh/powershell/cmd）。
- 新增 `pith sandbox status|cleanup|revoke`：查看沙箱后端、删除当前用户的
  AppContainer profile、从路径 ACL 移除授权；`install.ps1 -Uninstall` 会自动清理。
- 沙箱支持 `PITH_SANDBOX_READ_PATHS`（`;` 分隔）为用户目录下的
  node/python/pwsh 等工具追加只读/执行授权，并自动加入沙箱 PATH；
  拒绝指向家目录/祖先目录，避免 ACL 传播卡死。
- 新增 `pith sandbox exec <command>`：在当前工作区的沙箱内执行命令，
  便于排查工具兼容性；CLI 冒烟会验证工作区内/外写入。
- 插件清单新增 `readPaths`：为 AppContainer 插件追加只读/执行路径
  （相对清单目录解析）。
- 新增 `scripts/smoke_cli.py`（print + json + `doctor --json`）与 TUI
  regular 模式冒烟；`ci_windows.ps1` 覆盖 CLI/RPC、fullscreen/regular TUI；
  RPC 冒烟同时验证 `bash` 命令，fullscreen TUI 验证 `!shell`；
  冒烟使用中文+空格 `--agent-dir` 验证 UTF-8 路径。
- 新增 `windows-msvc-arm64` CMake preset（仅编译校验，不发布）。
- 新增 `docs/37-Windows沙箱评估.md`；AppContainer spike 通过并落地为
  Windows bash 的 workspace 沙箱后端：工作区 ACL 授权 + AppContainer 启动，
  工作区外写入由 OS 拒绝；PowerShell 在容器内 cwd 受限，因此沙箱 shell 使用 cmd。
  AppContainer profile 名带当前用户 SID 哈希，避免跨用户 SID 共享；
  插件宿主也支持 AppContainer（插件目录/命令/脚本仅授予只读执行）。
- MSVC 构建修复：C++26 映射到 `/std:c++latest`、`/utf-8`、
  `NOMINMAX`、`_CRT_SECURE_NO_WARNINGS`、models 内嵌字符串分片降到 16K
  规避 C2026、原生插件入口加 `PITH_PLUGIN_EXPORT`。
- 新增 `CMakePresets.json`（`windows-msvc` / `linux`）与
  `test_platform`；Windows 实机 **30/30 CTest 通过**（本地 socket server 统一走
  `platform::LoopbackListener`，不再有平台 skip）。

### 安全加固

- 沙箱 `write`/`edit` 改为从工作区根 `openat` + `O_NOFOLLOW` 逐级打开并
  通过同一 fd 写入，消除“先检查、后按路径打开”的 TOCTOU；工作区内嵌套目录
  照常创建。
- 项目信任检查补齐 `.pith/plugins`、`plugin-keys.json`、`keybindings.json`，
  仅含插件的仓库不再被自动信任。
- bash/插件/MCP 子进程 fork 后关闭继承 fd；插件与 MCP 子进程清除
  `*_API_KEY`/`*_TOKEN`/`*_SECRET`/`*_PASSWORD`/`*_CREDENTIAL*` 等环境变量
  （MCP 配置里的 `env` 在清除后显式注入）。
- native 插件 `library` 相对清单目录解析，`O_NOFOLLOW` 打开后对同一 fd 校验
  `sha256`；Linux 上用 `/proc/self/fd/<n>` 加载。
- OAuth 回调强制校验 `state`（缺失/不匹配即拒绝）；`auth.json` 改为
  临时文件 `0600` + `fsync` + 原子 rename。
- MCP HTTP 仅允许 https，`http://` 只放行 loopback；
  `PITH_ALLOW_INSECURE_MCP_HTTP=1` 可显式放行私网明文。
- TUI `!cmd` 与 RPC `bash` 现在都遵循 `--sandbox workspace`。

### 可靠性

- 工具/会话/事件/插件的 JSON 序列化统一用 `dump_json`（非法 UTF-8 替换为
  U+FFFD），修复读取二进制文件时 `type_error.316` 导致进程 abort。
- libcurl 回调中的异常改为暂存后在 `curl_easy_perform` 返回前重抛，不再穿过
  C 栈帧。
- 流式请求取消总时长硬上限，改为 idle 超时（默认 180s 无字节），长 thinking/
  长回复不再被截断；中止时把已输出的部分 assistant 文本落盘并补
  `message_end`/`turn_end`。
- Responses `response.failed` 与 Gemini `promptFeedback.blockReason` 保留真实
  错误并标记终态，不再误报“流中断”并空耗重试。
- 会话加载截掉崩溃留下的无换行损坏半行；`firstKeptEntryId` 失效时 compaction
  退化为“摘要 + 压缩后 entry”，不再回退整段历史。

### 工程化

- CMake 配置阶段强制 GCC 14+/Clang 17+、libcurl 8+、nlohmann/json 3.11+；
  Gitea workflow 不再回退 g++-13，缺少 GCC 14+ 时直接失败。
- 技能递归发现增加目录数/技能数上限。
- `pith plugin/auth/mcp <sub> --help` 统一返回用法。

## 0.1.15 — 2026-12-01

### 改进

- MCP：接受服务端把数字 request id 回显为字符串（如 `"1"`）的响应，
  避免这类 server 每次调用都等到超时。
- `cacheWarming: "streaming"`：只在工具执行期间预热 prompt cache，
  不在空闲时花钱；`off`/`idle` 语义不变。
- TUI：`!cmd` 写入 `bashExecution` 并进入模型上下文，`!!cmd` 只留在会话
  历史（`excludeFromContext`），与 pi 对齐。
- TUI：`wl-copy` 显式使用 `--type text/plain`，避免 Wayland 剪贴板管理器
  按内容猜测 MIME 类型后丢弃。
- TUI：插件 UI 超时/取消后唤醒主线程重绘，不再残留对话框。
- 流式重试：流在 `finish_reason`/终止事件前中断时，`ProviderError` 标记为
  “未经过 provider 重试”，agent 在尚未输出内容时仍会按预算重试，不再被
  provider 重试预算误挡。
- models.json 类型错误（如 `"contextWindow": "32000"`、`"reasoning": "yes"`）
  现在会输出明确 warning，而不是被静默回退；布尔字段解析改为容错。

## 0.1.14 — 2026-12-01

### 修复

- CLI：`--allow-unsigned-plugin`、`--allow-unsandboxed-native-plugins`、
  `--plugin-debug` 不再被误判为未知选项；`auth/mcp/plugin/doctor` 等子命令也
  接受写在前面的 `--agent-dir` / `--cwd`。
- `--no-builtin-tools` 只移除内置七件套，保留 MCP、插件与扩展工具。
- TUI：agent 运行中的插件 UI 请求会立即渲染并接受输入，修复界面看似冻结。
- 项目 trust：HOME 下的 `.agents/skills` 视为用户级全局技能，不再让家目录下
  所有仓库误弹出 trust；项目 `.agents/skills` 向上只查到仓库根。
- Skills：支持 Agent Skills 的 `~/.agents/skills` 与项目 `.agents/skills`
  （递归发现、YAML 块标量描述），并保持 pith 自有 `.pith/skills` 优先。
- `pith doctor` / `pith plugin doctor` 的错误与 `--strict` 警告返回非零；
  `pith auth check` 缺少凭据返回 1。
- 真实 API 测试：Anthropic 用例改用 `ANTHROPIC_API_KEY`，未设置时跳过，
  不再用 DeepSeek key 请求 Anthropic 端点导致 404 崩溃。
- 插件 UI tmux 冒烟显式 `--no-approve`，避免宿主机 `.agents/skills` 触发
  trust 弹窗吞掉测试输入。
- bash：完整输出写入临时文件失败时，返回 `details.fullOutputError`、RPC
  `fullOutputError` 与会话脚注，不再静默丢弃原因。
- `--tools` 显式白名单不再默认暴露插件/扩展工具：只有 MCP（`mcp__`）按原语义
  保留，自定义工具必须显式列出；`--no-builtin-tools` 行为不变。
- `auth check` 同时接受 `PITH_API_KEY` 与 provider 环境变量，输出
  `OK (env)`；无参数且 auth.json 缺失返回 1。
- 项目 trust 与 `.agents/skills` 的 HOME 边界改用 `weakly_canonical`，
  符号链接 HOME 下不再越过 HOME 扫描。

### 文档

- 新增 `docs/35-pi-1.7.0对比与现状.md`：pi 1.6.1/1.7.0 增量、当前
  HEAD 能力矩阵、b0fbb67 新风险与 0.1.14 候选。
- `docs/33` 更新基线/版本/提交数/风险表；`docs/32` 标注 1.6.0 历史时点；
  `README` 增加 docs/35 入口。

## 0.1.13 — 2026-11-29

### 发布与校验

- SBOM 运行时组件按平台/编译器选择：AppleClang → `libc++`，GCC/Clang
  → `libstdc++`，不再在 macOS 上误标 `libstdc++`。
- 新增 `check_release_assets.sh`：一键校验 tar.gz/sha256/build-info/SBOM
  与可选 Ed25519 签名；docs/34 的发布后验证改为优先使用该脚本。
- `release_ops.sh` 新增 `status`/`assets`/`download`，可在登录态下查看
  workflow、列出并下载 Release 资产；`check_release_assets.sh` 支持跨平台包
  （目标平台不匹配时跳过执行，用本机 `pith` 验签）。

## 0.1.12 — 2026-11-29

### 稳定性

- 会话读取新增一致快照（`Session::snapshot()`）：RPC `get_entries`/`get_tree`/
  `get_fork_messages`、HTML 导出与会话名读取不再直接遍历 agent 正在追加的内部
  deque，消除与写线程的数据竞争。
- `read`/`grep` 拒绝 `/dev/zero`、FIFO 等非普通文件，避免 `file_size==0`
  时的无限读或挂起。
- JSON 扩展的 `before_tool`/`after_tool` hook 继承 workspace 沙箱，不再绕过
  写边界；hook 命令的读仍不受限（与 read/grep 语义一致）。
- 插件宿主：写管道改为非阻塞 + 5s 超时；`stop()` 在 SIGTERM 后等待 1s 再
  SIGKILL；单行输入上限 16 MB，慢插件或恶意输出不再拖死 agent 线程。
- compaction：`tokensAfter` 计入 system/tools；摘要请求触发
  `context`/`before_provider_headers`/`before_provider_request` 并带
  provider/model/session 元数据；兜底切点收益不足时跳过，避免重复压缩。
- 重试总预算：provider 已重试的次数从 agent 自动重试中扣除（默认不再叠成
  4×4 次请求）；agent 层等待尊重 `Retry-After`，普通流解析错误仍可兜底重试。
- TUI 渲染模型并发：`io_` 改为递归锁，事件渲染、工具折叠、滚动、搜索、
  选择与会话树跳转统一串行化，消除 worker 与主线程对 transcript/tool_view
  的竞争。
- 插件沙箱：macOS 在 exec 前用 `sandbox-exec` 包装进程外插件；Linux
  landlock 从整棵 `/dev` 收窄到具体设备（`/dev/shm` 仍禁止）。新增插件
  沙箱测试，环境无法应用后端时自动跳过。
- workspace 沙箱下默认跳过进程内 native 插件（无法约束），新增
  `--allow-unsandboxed-native-plugins` 作为显式信任例外。
- abort 跳过剩余工具时补齐 `tool_start` 事件，事件流不再出现“无 start 的 end”；
  移除未使用的 steering 中断回调参数。

### 正确性（M17）

- Anthropic 请求补齐 `max_tokens` 与旧模型的 `budget_tokens`；`output_config.effort`
  只对 adaptive thinking 发送，修复 Claude 直连必然 400 的问题。
- `max_tokens` 按模型目录注入请求；模型未声明时兜底 16K。
- `stopReason=error`/`content_filter`/未知值不再当作完成；`length` 且带工具调用时
  不执行工具，全部返回“参数可能被截断”的错误结果；abort/error 路径补 `turn_end`。
- OpenAI/Anthropic/Gemini/Responses/Bedrock 流解析器校验终止事件，半截响应当错误
  而非成功。
- MCP `CallToolResult` 分块转换：保留图片、`structuredContent`、resource link；
  超过 20 KB 中截并把完整输出写入临时文件；工具名按 provider 限制规范化到 64 字符；
  stdio 读缓冲增加 16 MB 单行上限。
- 插件工具执行不再受 5 秒硬超时限制，支持 abort；`session_before_*`/`context`/
  `before_provider_request` 等钩子内的同步 UI 请求快速失败，避免与主线程互等。
- 新增插件事件 `input`、`before_agent_start`（可改写/拒绝输入）、`user_bash`
  （TUI `!` 命令可审计/拒绝/改写）与 `agent_settled`。

### 会话与长任务（M18）

- 会话加载兼容 pi v1/v2：v1 自动补 `id`/`parentId`，`firstKeptEntryIndex` 转
  `firstKeptEntryId`；v2 的 `hookMessage` 角色迁移为 `custom`；迁移结果原子重写。
- 坏行、重复 id、悬空 `parentId` 改为跳过/保留并告警，不再拒绝整个会话。
- 消息投影补齐 `context_edit`（改写或移除）、`custom_message`、`bashExecution`、
  `custom` 与 summary 角色，旧会话可以正确进入模型上下文。
- resume 与 RPC `switch_session` 采用会话 header 的 cwd，支持跨目录继续会话。
- steering 与 pi 对齐：不再中断当前工具批，等批结束再进入下一轮。
- 单轮长任务可在 assistant 边界做 split-turn 压缩；token 估算不再重复计
  system/tools。
- auto-retry 不再重试 401/400；`AGENTS.md`/`CLAUDE.md` 不再被 project trust
  门控，只有 `.pith`/`.agents/skills` 等项目资源需要信任。

### 协议与成本（M19 部分）

- Gemini：请求按 thinking level 发送 `thinkingConfig`（`includeThoughts`、
  `MINIMAL/LOW/MEDIUM/HIGH`，关闭时 `thinkingBudget: 0`）；解析并回放
  `thoughtSignature`（text/thinking/toolCall），`thoughtsTokenCount` 计入 output。
- OpenAI 兼容：reasoning 字段兼容 `reasoning_content`/`reasoning`/`reasoning_text`，
  每个 chunk 只取第一个非空值；usage 解析 `cache_write_tokens` 并从 input 扣除。
- Anthropic：解析 `cache_creation.ephemeral_1h_input_tokens`，1h cache write 按
  2× input 计价。
- 模型目录重新生成：新增 `bedrock-converse-stream` 的 208 个模型（共 1555 个 /
  40 provider）；运行时从 bedrock baseUrl 推导 region。
- Anthropic message threads：按会话记录前缀哈希与回复 id，后续请求只发送新增
  消息并带 `thread: continue`；前缀变化时新建 thread；`thread_not_found` 等
  错误自动重发一次，端点不支持时退回普通请求并关闭该会话的 threads。

### 扩展（M20 部分）

- 新增插件事件 `before_provider_headers`（可改写每个请求的 HTTP 头）、
  `ui_prompt_start`/`ui_prompt_end`、`session_info_changed`、`project_trust`、
  `session_compact`/`session_compact_failed`。
- 修复 TUI 权限/插件 confirm 的“拒绝”路径：`permission_answer_` 改为
  `optional<bool>`，按 `n`/Esc 不再等待到超时。
- 请求头支持按请求追加（`ChatRequest.extra_headers`），覆盖 OpenAI/Anthropic/
  Responses/Gemini/Azure/Bedrock。
- 插件命令与快捷键：清单 `commands`/`keybindings`，TUI `/` 补全、`/name` 执行、
  RPC `get_commands` 与 `prompt` 展开；插件通过 `command/execute` 返回 prompt/message。
- 新增零依赖 Python RPC SDK（`sdk/python/pith_rpc.py`）：请求/事件/权限回调、
  超时与进程管理，附 fake 对端测试和示例；`scripts/ci.sh` 会跑离线冒烟。

### 构建与发布

- 修复 C++26 在 libc++ 下 `std::expected` 与 nlohmann 比较约束递归导致的编译失败；
  C++26 全量构建与测试重新可用。
- `fake_native_plugin` 显式链接 nlohmann，干净 macOS 构建不再依赖手工 include 路径。
- `find_package(pith)` 补齐 CURL/Threads/PNG/JPEG 依赖与版本宏。
- `install.sh` 按语义版本选择最新产物，不再把 0.1.11 装成 0.1.9。
- release 构建启用测试并在上传前校验产物；CI 恢复 C++26 + C++23 双档。
- 新增 `check_release_meta.sh`（CMake/CHANGELOG/tag 版本一致）与
  `check_install.sh`（临时安装 + `find_package(pith)` 消费者编译）；
  CI 接入两项检查，release 在构建前校验版本元数据。
- 新增手动 `ci-macos.yml`（C++23 + Werror）与 `ci-sanitize.yml`
  （ASan/UBSan，C++23），用于平台与内存错误门禁。
- release workflow 在缺少 `RELEASE_SIGNING_SEED` 时直接失败，避免未签名
  产物发布后自检去下载不存在的 `.sig.json`；本地 `release.sh` 会提示未签名。
- 安装面收敛：只安装 base/tool_api/tool/plugin 的公共头，与导出的
  `pithTargets` 一致；`check_install.sh` 的消费者现在链接 `pith::pith_plugin`
  并包含四类公共头。
- `release.sh`/`ci.sh`/`bench.sh` 适配 macOS：无 `nproc` 时回退
  `sysctl -n hw.ncpu`；`release.sh` 无 `sha256sum` 时回退 `shasum -a 256`。
- 新增手动 `release-macos.yml`：在 `v*` tag 上构建 darwin 产物、跑测试、
  校验 sha256/签名，并以 workflow artifact 上传（尚未自动附到 Gitea Release）。
- 新增 `docs/34-发布检查清单.md`：本地门禁、真机矩阵、推送/验证/回退流程。

### 其他

- JSON/RPC 事件与 pi 1.6.0 对拍：新增 `session`、`turn_end`、`agent_settled`；
  user/system/toolResult 补齐 `message_start`/`message_end`；
  `message_update.assistantMessageEvent` 覆盖 `text_*`/`thinking_*`/
  `toolcall_start|delta|end`；`tool_execution_end` 增加 `durationMs`；
  `agent_end` 增加 `messages`/`willRetry`（保留 `reason`/`error`）。
- RPC `get_state` 增加 `isCompacting`、`steeringMode`、`followUpMode`，
  `contextWindow` 返回模型窗口，`model.name` 使用 models.json 显示名。
- `get_messages` 与 `messageCount` 不再包含 system prompt（与 pi 一致）。
- 新增 `tests/test_golden.cpp` 与 `tests/golden/*.jsonl`；`PITH_UPDATE_GOLDEN=1`
  显式更新。
- 修复 macOS libc++ 不支持 `std::chrono::current_zone()` 导致的构建失败。
- 插件补齐 M14 剩余事件：`context`（每次 LLM 请求前改写消息，不含 system）、
  `model_select`（set/cycle 通知，含 previousModel）、`resources_discover`
  （插件提供 skills/prompts/themes 路径）。
- 插件事件继续补齐：`message_update`（含 assistantMessageEvent/delta/channel/
  phase）、`thinking_level_select`（含 previousLevel）、
  `tool_execution_update.partialResult`。
- models.json 支持 `thinkingLevelMap`（null 关闭 thinking）与 `compat` 子集
  （reasoningEffort / maxTokensField / reasoningContent / thinkingFormat）；
  `apiKey` 支持 `!command`，`$$` / `$!` 转义。OpenAI Chat Completions 按 compat
  调整请求字段。
- models.json 支持 provider 级 `modelOverrides`（按字段合并）与 `cost.tiers`
  （请求级阶梯价，按总输入 token 选择档位）。
- models.json 支持 `samplingParams` / `samplingParamsByThinkingLevel`（OpenAI
  兼容请求体最后合并）与 `inputLimits.maxRequestBytes`（请求体上限）。
- models.json 支持 provider/model 级 `headers` 与 provider `authHeader`；
  model 级同名头覆盖 provider，值支持环境变量与 `!command`。
- 内置模型目录改为从 pi provider 目录生成（`scripts/gen_models.py`：
  约 1350 个模型 / 40 provider），`data/models.extra.json` 补充 Mistral/Ollama/
  LM Studio；生成结果按 60 KB 分片嵌入，避免超长字符串字面量告警。
- API key 环境变量按 provider 解析（`provider_env_key`），新增 OpenRouter、
  NVIDIA、HuggingFace、Moonshot、MiniMax、Z.ai、OpenCode 等 provider 的默认
  baseUrl/api/env；未知 provider 保留 OPENAI/DEEPSEEK 回退。
- `baseUrl` 支持 `{ENV_NAME}` 占位符（Cloudflare），请求前展开并给出缺失变量名。
- Anthropic Messages 统一请求 `{baseUrl}/v1/messages`（与 pi 一致），修复
  Anthropic/MiniMax/OpenRouter 等兼容端点；Gemini 兼容带 `/v1beta` 的 baseUrl。
- `--list-models` 列宽自适应；Ctrl+P 未配置 models 时只循环可用模型
  （auth.json / 环境变量 / 自定义 apiKey / 本地 Ollama、LM Studio）。
- 新增 Anthropic（Claude Pro/Max）浏览器 OAuth：PKCE S256、本地回调服务器
  （端口占用自动回退）、复制码模式（`PITH_OAUTH_PASTE=1`）、token 交换与
  自动刷新；运行时使用 Bearer + Claude Code 身份头与 system 块。
- 新增 `inputLimits.images.resize`：请求前按模型限制缩放图片块（PNG/JPEG，
  maxWidth/maxHeight/maxBytes/jpegQuality，逐级 0.75 缩小），会话保留原图；
  libpng/libjpeg 为可选构建依赖，缺失时自动跳过缩放。
- OpenAI 兼容请求按 pi 的 detectCompat 推断 compat：stream_options 用量、
  store、developer 角色、strict、max_tokens/max_completion_tokens；
  新增 zai / qwen / together / ant-ling / string-thinking 思考格式。
- Anthropic compat 新增 `forceAdaptiveThinking`（adaptive thinking）与
  `supportsTemperature`（thinking 开启或模型不支持时不发 temperature）。
- `find` / `grep` 的忽略规则支持 `.gitignore`、`.ignore`、`.fdignore` 与
  `.git/info/exclude`，从搜索目录向上继承到最近 git 仓库根；嵌套仓库只隔离
  外层 git 规则，`.ignore`/`.fdignore` 仍然生效。
- models.json compat 新增 `sendSessionAffinityHeaders` / `sessionAffinityFormat`
  （`openai` / `openai-nosession` / `openrouter`）：OpenAI Chat、Responses 与
  Anthropic 请求按 pi 语义携带会话亲和头，默认仅 OpenRouter 开启；会话 ID
  来自会话 header，提升 prompt cache 路由命中。
- OpenAI prompt cache：`promptCacheKeyMode` / `supportsLongCacheRetention`，
  cache retention 非 none 时发送 `prompt_cache_key`（64 码点截断），long 且
  支持时追加 `prompt_cache_retention: "24h"`；Chat/Responses 均支持。

## 0.1.11 — 2026-11-20

- `pith doctor --fix-all`：目录 + 损坏 settings/信任库一次修复，保留备份。
- `pith doctor` 检测 settings.json 语法错误；`--fix --fix-settings` 备份并重建。
- `pith doctor --fix --fix-trust`：损坏的 `plugin-keys.json` 备份为
  `.bak-<epoch>` 后重建空信任库；有效文件不动。
- RPC 实时 `plugin_hook` 通知：钩子的插件/动作/字段/耗时以事件流推送。
- RPC `get_plugins`：导出插件清单、签名状态、最近钩子与流事件丢弃计数。
- `pith doctor --fix --init-settings`：settings.json 缺失时写入最小默认模板，
  已有文件永不覆盖。
- TUI 渲染整帧缓冲一次写出，减少 syscall；`PITH_TUI_STATS` 增加 slow 帧计数。
- TUI 状态栏增加 git 分支（支持 worktree 与 detached 短 hash），上下文占用
  ≥50% 用 warning 色、≥75% 用 error 色；状态栏宽度计算兼容 ANSI 着色。
- TUI 启动页复用 pi 的 4×2 半块 “Pi” mark，并在右侧追加相接的 “th”
  半块字形，整体视觉组成 “Pith”；品牌色按 pi 的终端色彩模式输出
  （truecolor 或 256 色近似），Apple Terminal 回退为 `pith` wordmark。
  版本号改为 CMake 注入的真实版本（不再硬编码 0.1.0）；`/changelog` 与
  `/bug` 同步使用 `PITH_VERSION`。
- `pith --help` 扩充命令列表、分组选项、示例、环境变量、内置工具与文档入口；
  新增 `-v` 版本别名；`doctor` / `sign` / `verify` 支持 `--help`。
- `provider_stream_event` 单插件预算（默认 500 事件/秒、2 MiB/秒）：
  超出丢弃并计数，`/plugins` 与退出提示；不影响普通事件。

## 0.1.10 — 2026-11-20

- SBOM 依赖关系图：为 pith/stdexec/nlohmann/libcurl/libstdc++ 添加
  `bom-ref` 与 `dependsOn`，发布自检校验引用完整性。

## 0.1.9 — 2026-11-20

- build-info/SBOM 依赖元数据改由 CMake configure 生成
  （`build-info-deps.json`），打包时不再调用 compiler/curl-config/ldd。
- TUI 渲染统计：`PITH_TUI_STATS=1` 在 footer 显示帧耗时，退出时输出汇总。
- 基准新增 `markdown_render`（2750 行混合 Markdown）；CI 基线按高负载观测值
  校准，避免并发 job 噪声告警。

## 0.1.8 — 2026-11-19

- 基准回归检查：`scripts/bench.sh --check` + `bench/baseline.json`；
  新增手动/每周 Gitea workflow（默认告警，`PITH_BENCH_STRICT=1` 才失败）。
- 基准构建不启用 `PICPP_WERROR`，规避 GCC 14 `-O3` 的 std::string 误报；
  `first_line` 局部抑制 `-Warray-bounds`/`-Wstringop-overread`。
- CI 基准使用独立 `bench/baseline-ci.json`，避免 runner 与开发机硬件差异。

## 0.1.7 — 2026-11-19

- 插件事件订阅：清单 `events` 支持 `*` 通配；未订阅事件/流事件不产生请求或
  序列化开销。
- `scripts/release_ops.sh`：Release 列表、删除（可选删 tag）、重传资产、
  重跑发布 workflow；支持 `--dry-run`/`--replace`。
- 性能基准：`bench/bench.cpp` + `scripts/bench.sh`，覆盖工具批次、上下文估算、
  流事件聚合、缓存决策与启动耗时；结果见 `docs/30-性能基准.md`。

## 0.1.6 — 2026-11-19

- 发布产物附带 CycloneDX 1.5 SBOM（`*.cdx.json`，含 stdexec/nlohmann/libcurl/
  glibc/libstdc++ 与 pith 二进制 SHA-256）；发布后自检校验 BOM。
- `provider_stream_event` 节流：按 100ms / 1024 字符聚合文本与工具增量，
  `stop`/`error` 立即透传。
- `pith doctor --fix`：创建缺失的 agent/sessions 目录（不改配置、不信任项目）。

## 0.1.5 — 2026-11-19

- TUI `/plugins`：查看插件签名状态、能力、工具与最近钩子记录（只读）。
- 缓存预热与 fallback 一致性：provider 代次校验、fallback 应答不预热、
  切换模型清理缓存状态。
- 发布产物附带 `build-info.json`（版本、commit、编译器、C++ 标准、
  stdexec commit、nlohmann/libcurl 版本、构建时间）；发布后自检会校验版本。
- 修复 build-info 的 `dirty` 误判（`git diff` 不接受 `--untracked-files`）。

## 0.1.4 — 2026-11-18

- `pith doctor [--json] [--strict]`：环境、设置、信任、凭据、模型、MCP、插件、
  资源的一站式只读体检。
- `pith plugin doctor [--json] [--strict]`：检查插件签名、哈希、能力与清单问题。
- `pith sign/verify` 与 `pith plugin trust` 支持只含 base64 公钥的 `.pub` 文件。
- 发布 workflow 增加“下载资产 → sha256 → 验签 → 解压运行”自检。

## 0.1.3 — 2026-11-18

### provider 与可靠性

- `provider_stream_event`：插件观察归一化的流式 chunk（文本/思考/工具增量/
  stop/usage），含 provider/api/model 元数据；仅通知，不影响结果。
- `after_provider_response` 覆盖 4xx/5xx；provider `on_response` 在响应头结束时回调。
- 重试/fallback 协同：错误分类 `ProviderError`、前置 provider 快速失败、
  失败 provider 30s 冷却、`aborted` 不触发切换。
- 全部 provider 冷却时探测最早恢复项，避免直接失败。

### 可观测性与诊断

- 插件诊断：`--plugin-debug` / `PITH_PLUGIN_DEBUG=1` 输出取消、改写、拒绝、
  错误与耗时；`Manager::recent_hooks()` 保留最近 200 条。

### 发布与签名

- `pith sign` / `pith verify`：发布产物 Ed25519 签名（`.sig.json`）。
- `release.sh` 在配置 `PITH_SIGNING_SEED` 时自动签名 tar.gz。
- Release 资产附带 `.sig.json`；可用 `pith verify <file> --key-id pith-release-2026`。
- 修复 GCC 14 `-O3` 下的 `-Warray-bounds` 误报。

## 0.1.2 — 2026-11-18

### 插件 SDK

- Ed25519 签名与信任库：`pith plugin keygen/sign/trust`；native 插件默认拒绝
  未签名，`--allow-unsigned-plugin` 仅放行未签名/未知密钥；签名清单含 `sha256`。
- `session_before_new/fork/clone/switch/tree/compact` 拦截：可取消或改写
  `path`/`targetId`/`instructions`；TUI 提示原因，RPC 返回错误。
- `before_provider_request`：可改写 `system`/`messages`/`tools`/`thinking`/
  `effort`/`maxTokens`/`temperature`/`cacheRetention`。
- `after_provider_response`：响应头结束时通知 `status`/`headers`，含 4xx/5xx。
- `session_shutdown`：Runtime 析构通知；停止插件先等待退出再 `SIGTERM`。
- 修复 native 插件收不到事件；忽略 `SIGPIPE`，管道断开不再杀进程。

### 模型与 provider

- `data/models.json` 单一数据源（12 模型 / 10 provider），构建时嵌入。
- 虚拟模型别名 + `fallbacks` 链，失败且未输出增量时自动切换。
- 新增 OpenRouter/Groq/Mistral/xAI/Together/Fireworks/Cerebras/Ollama/
  LM Studio provider 默认。

### 工程与发布

- Gitea Actions：`runs-on: linux`、独立构建目录、磁盘清理、tag 自动发布。
- stdexec 改用 archive 下载 + SHA256 校验，避免镜像 git clone 卡顿。
- 版本统一由 `project(VERSION)` 注入；`scripts/release.sh`/`install.sh` 全链路验证。
- 修复 `--thinking=` 悬垂 `string_view`（GCC 13 下生效）与剪贴板 `SIGPIPE`。

### 验证

- C++26 `PICPP_WERROR=ON`：0 warning，27/27 测试。
- C++23 完整 CI：27/27，模块边界检查通过。

## 0.1.1 — 2026-11-17

首个可发布基线：模块化重构、TUI、MCP、RPC、会话/压缩、工具生态、插件 C ABI
与进程外宿主、模型目录、静态运行时发布产物。
