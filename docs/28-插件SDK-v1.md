# 插件 SDK v1

> 状态：M14 起步（2026-11-17）。已落地稳定 C ABI 头与 `pith-plugin.json`
> 清单解析/发现；进程外 JSON-RPC 宿主与运行时集成在后续阶段。

## 一、双层插件模型

| 层 | 形态 | 适用 | 稳定性 |
|---|---|---|---|
| 进程外 | 子进程 + JSONL/JSON-RPC | 第三方、任意语言、崩溃隔离 | 协议 v1 |
| 进程内 | 动态库 + C ABI | 可信、高性能插件 | ABI v1 |
| 内置 | 编译进主程序 | 官方工具/前端 | 无 ABI 承诺 |

第三方边界只使用 C 字符串与不透明句柄；不跨边界传 `std::string`、
`nlohmann::json`、异常或 STL 容器。

## 二、C ABI

头文件：`include/pith/plugin/plugin_v1.h`

```c
#define PITH_PLUGIN_API_VERSION 1u
#define PITH_PLUGIN_ENTRY_SYMBOL "pith_plugin_entry_v1"

struct pith_host_api_v1 {
  uint32_t abi_version;
  void* user;
  pith_log_fn log;
  pith_register_tool_fn register_tool;
  pith_ui_request_fn ui_request;
};

struct pith_plugin_v1 {
  uint32_t abi_version;
  const char* name;
  const char* version;
  void* (*create)(const pith_host_api_v1* host);
  void (*destroy)(void* instance);
  int (*on_event)(void* instance, const char* event, const char* payload_json);
  char* (*call_tool)(void* instance, const char* name, const char* arguments_json);
  void (*free_string)(char* text);
};
```

约定：

- 所有字符串 UTF-8；返回字符串由插件分配，宿主调用 `free_string`；
- 跨边界不抛异常；错误用返回码 / 错误 JSON；
- 宿主与插件通过 `abi_version` 握手，不兼容拒绝加载；
- 动态库导出 `pith_plugin_entry_v1`，返回 `const pith_plugin_v1*`。

## 三、清单 `pith-plugin.json`

```json
{
  "name": "demo",
  "version": "1.0.0",
  "apiVersion": 1,
  "command": "demo-plugin",
  "args": ["--stdio"],
  "readPaths": ["libs", "C:/tools/shared-runtime"],
  "capabilities": ["tool", "event", "ui"],
  "events": ["tool_call", "session_before_*", "provider_stream_event"],
  "tools": [
    {
      "name": "demo_echo",
      "description": "Echo text",
      "parameters": {"type": "object", "properties": {"text": {"type": "string"}}}
    }
  ],
  "commands": [
    {"name": "deploy", "description": "Deploy a service", "argumentHint": "[env]"}
  ],
  "keybindings": {"ctrl-g": "deploy"}
}
```

### 插件命令

清单声明 `commands` 后：

1. TUI 的 `/` 补全与 RPC `get_commands` 会出现该命令（`source: "plugin"`）；
2. 用户执行 `/deploy prod` 时，宿主向插件发送：
   ```json
   {"id": 7, "method": "command/execute",
    "params": {"name": "deploy", "arguments": "prod"}}
   ```
3. 插件返回 `{"prompt": "..."}` 时，宿主把该文本作为新一轮 prompt；
   返回 `{"message": "..."}` 时只显示提示；两者都没有则视为已处理。

`keybindings` 中的键使用 pith 的按键 id（如 `ctrl+g`、`ctrl+p`），TUI 会把它
注册为 `plugin.<command>` 动作；按键在空闲时触发对应 `/command`。

### 签名（Ed25519）

```json
{
  "name": "demo",
  "version": "1.0.0",
  "apiVersion": 1,
  "library": "libdemo.so",
  "sha256": "<库文件 SHA-256>",
  "signature": {
    "algorithm": "ed25519",
    "keyId": "acme",
    "value": "<base64(64 字节签名)>"
  }
}
```

- 待签名载荷：清单去掉 `signature` 字段后的规范化 JSON（对象键排序、无空白）。
- `library` 为相对路径时相对清单所在目录解析（不是进程 CWD）；加载时以
  `O_NOFOLLOW` 打开、对同一个 fd 校验 `sha256`，Linux 上直接以
  `/proc/self/fd/<n>` `dlopen`，避免“校验的文件”和“加载的文件”不一致。
- native 插件（`library`）默认**必须**验签通过；`sha256` 也必填，加载时校验
  库文件哈希，因此签名间接绑定二进制内容。
- 进程外插件允许未签名，但 `pith plugin list` 会标注状态。
- 签名无效（清单被改）无论是否 `--allow-unsigned-plugin` 都拒绝。
- 签名覆盖清单字段（`command`/`args`/`tools`/`sha256` 等），不覆盖进程外插件
  可执行文件本体；需要二进制级完整性时使用 native 插件 + `sha256`。
- 信任库：`~/.pith/plugin-keys.json`（项目 `.pith/plugin-keys.json` 可覆盖）：

```json
{"keys": {"acme": {"publicKey": "<base64(32 字节公钥)>"}}}
```

CLI：

```bash
pith plugin keygen [--out <key.json>] [--key-id <id>]  # 生成密钥，权限 0600
pith plugin trust <key.json | base64 公钥>             # 加入信任库
pith plugin sign <插件目录|清单> [--key <key.json>]     # 签名清单
pith plugin list                                       # 显示 signature: valid/unsigned/...
```

`--allow-unsigned-plugin` 仅放行未签名/未知密钥的 native 插件，不放过签名无效。

发现路径：

- `~/.pith/plugins/*/pith-plugin.json`
- `<cwd>/.pith/plugins/*/pith-plugin.json`（需要项目 trust）
- `--plugin <path>` 显式路径

当前校验：

- `name` 非空；
- `apiVersion` 必须为 1；
- 至少提供 `command`、`library`、`tools` 或 `commands`；
- `commands` 声明 `/name` 命令；`keybindings` 把按键映射到已声明命令；
- 每个工具必须有 `name`。

## 四、进程外协议（v1 规划）

- 传输：stdin/stdout，逐行 JSON；
- 握手：`initialize`（name/version/apiVersion/capabilities）→ `initialized`；
- 工具：`tool/execute` 请求 → `{output, isError, details}`；
- 事件：`event` 通知（`tool_call` / `tool_result` / `turn_end` / `session_start` …）；
- 会话前置拦截：`session_before` 请求 → `{allow|cancel, reason, payload}`；
- 上下文改写：`context` 请求 → `{messages}`（不含 system，返回 `{messages}` 替换）；
- 资源发现：`resources_discover` 请求 → `{skillPaths, promptPaths, themePaths}`；
- 模型切换：`model_select` 通知（`model` / `previousModel` / `source`）；
- provider 请求改写：`before_provider_request` 请求 → `{payload}`；
- provider 响应通知：`after_provider_response`（status + headers，含非 2xx）；
- 流事件观察：`provider_stream_event`（provider/api/model + 归一化 data）；
- 生命周期结束：`session_shutdown` 通知（会话文件、cwd）；
- UI：`ui/request` ↔ `ui/response`；
- 超时、stderr 转发、崩溃隔离、重启策略。

## 五、安全

- 项目插件走 trust 门控；默认不授予网络/文件写权限；
- capability 显式声明，宿主按能力放行；
- 进程外插件支持超时、输出上限、崩溃隔离；
- C ABI 插件加载前校验版本/ABI；声明 `sha256` 时校验库文件哈希；
- Ed25519 签名 + 用户信任库；native 插件默认拒绝未签名；
- `sandbox: workspace` 为进程外插件启用写路径限制（Linux landlock，
  macOS sandbox-exec，Windows AppContainer + cmd）；
- Windows AppContainer 下 `readPaths` 用于给插件目录/命令/脚本之外的
  native 依赖追加只读+执行授权（相对清单目录解析）；
- workspace 模式下进程内 native 插件默认跳过（宿主无法约束），
  需要显式 `--allow-unsandboxed-native-plugins`；
- 后续：证书链/发布者身份、WASM/WASI 沙箱。

### 发布产物签名

`pith sign` / `pith verify` 使用同一套 Ed25519 原语：

```bash
pith sign pith-0.1.3-linux-x86_64.tar.gz --key release-key.json
# -> <artifact>.sig.json {algorithm,keyId,publicKey,value}

pith plugin trust release/pith-release.pub --key-id pith-release-2026
pith verify pith-0.1.3-linux-x86_64.tar.gz \
  --sig pith-0.1.3-linux-x86_64.tar.gz.sig.json --key-id pith-release-2026
```

- 签名覆盖文件全部字节；`verify` 要求显式可信公钥（`--key` 或信任库 `--key-id`），
  并校验 sidecar 内嵌公钥与可信公钥一致。
- `release.sh` 在 `PITH_SIGNING_SEED` 存在时自动签名，CI 发布附带 `.sig.json`。

### 诊断

`--plugin-debug` 或 `PITH_PLUGIN_DEBUG=1` 输出插件钩子动作到 stderr：

```text
pith: plugin demo: tool_call deny 0.3ms  拒绝原因
pith: plugin demo: tool_call rewrite [arguments] 0.4ms  echo
pith: plugin demo: before_provider_request rewrite [system] 0.2ms
pith: plugin demo: session_before_switch cancel 0.2ms  原因
```

- 只记录**有效动作**（cancel/rewrite/deny/error），放行不记录，避免噪声。
- 每条记录含插件名、钩子、动作、改动字段、耗时与简短说明。
- `Manager::recent_hooks()` 保留最近 200 条，供测试/未来 `/plugins` 面板使用。
- 诊断在 Manager 内无锁外调用：观察者异常不会影响主流程。
- RPC 模式会实时推送 `plugin_hook` 通知；客户端也可轮询 `get_plugins`。

### 插件体检

```bash
pith plugin doctor            # 人读（error 退出码 1）
pith plugin doctor --json     # 机器可读
pith plugin doctor --strict   # error 或 warning 时退出码 1
```

TUI 里可用 `/plugins` 查看同一套状态（签名、能力、工具与最近钩子记录）；
需要逐条诊断信息时用 `--plugin-debug`。

检查项：

- 清单可解析、插件名不重复（`discover_plugins` 的警告计为 error）。
- 签名状态（valid/unsigned/unknown-key/invalid/malformed）与 keyId。
- native 插件必须验签通过且提供 `sha256`。
- 进程外未签名仅告警；未知密钥/签名无效计为 error。
- 输出能力、工具列表、库路径与哈希。

## 六、当前实现

- `include/pith/plugin/plugin_v1.h`：稳定 C ABI。
- `src/plugin/manifest.{hpp,cpp}`：清单解析、发现、校验。
- `src/plugin/host.{hpp,cpp}`：进程外宿主（initialize / tool/execute /
  shutdown，JSONL 请求-响应、超时、子进程生命周期）。
- `src/plugin/native.{hpp,cpp}`：进程内宿主（dlopen、ABI 校验、host 回调、
  `register_tool` / `call_tool` / `free_string`）；清单可用 `library` 指定 `.so`。
- `src/plugin/signature.{hpp,cpp}`：规范化载荷、Ed25519 验签、信任库、策略。
- `src/base/ed25519.cpp` / `src/base/sha512.cpp` / `src/base/base64.cpp`：
  自包含密码学原语（RFC 8032 测试向量覆盖）。
- `tests/test_plugin.cpp` / `tests/test_plugin_host.cpp` /
  `tests/test_plugin_native.cpp` / `tests/test_plugin_cli.cpp` /
  `tests/test_plugin_signature.cpp` / `tests/test_crypto.cpp`：
  清单、ABI、fake 进程插件、fake `.so`、CLI add/remove/list、签名与验签。
- 事件转发：`session_start`、`agent_start`、`turn_start`/`turn_end`、
  `message_start` / `message_update` / `message_end`（system/user/assistant/
  toolResult；`message_update` 携带 `assistantMessageEvent`、`delta`、
  `channel` 与 `phase`）、`tool_execution_start/update/end`
  （`update` 携带 `partialResult`）、`compaction_start/end`、
  `auto_retry_start/end`、`agent_end`；`tool_call` / `tool_result` 仍由
  before/after hook 发送。
- `context`：每次 LLM 请求前把不含 system 的消息数组交给插件；返回
  `{messages}` 时替换请求消息。未订阅时不安装钩子，无序列化开销。
- `resources_discover`：`session_start` 后触发，插件返回
  `skillPaths` / `promptPaths` / `themePaths`；skills/prompts 合并进资源，
  themes 由 TUI 作为额外主题目录加载。
- `model_select`：`/model`、Ctrl+P 与 RPC `set_model` 切换成功后通知
  `{model, previousModel, source}`，`source` 为 `set` / `cycle`。
- `thinking_level_select`：TUI、RPC 或切换模型导致 thinking 级别变化时通知
  `{level, previousLevel}`。
- 插件 UI：`Manager::set_ui_handler`（进程外 `ui/request`、进程内
  `host.ui_request`）；fake 进程插件与 fake `.so` 均覆盖。
- 工具拦截：`AgentOptions::intercept_tool` + `Manager::intercept_tool`；
  进程外插件通过 `tool_call` 请求返回 `{allow,arguments,reason}`，
  可拒绝或改写参数；超时/错误时放行。
- 供应链：清单 `sha256` 校验 `library` 文件；`pith plugin add` 支持本地路径、
  `file://`、http(s)/git/ssh 源（`git clone --depth 1`）。
- 环境隔离：进程外插件子进程启动前清除 `*_API_KEY` / `*_TOKEN` /
  `*_SECRET` / `*_PASSWORD` / `*_CREDENTIAL*` 等变量，避免把宿主凭据带给
  第三方插件；插件需要额外变量时应由运行环境显式提供。
- capability 门控：`tool` 才注册工具/参与拦截，`event` 才接收事件与参与
  会话拦截，`ui` 才能发 UI 请求。
- 事件订阅：清单 `events` 支持 `*` 通配（如 `session_before_*`）；为空表示全部。
  未订阅的事件不会走插件请求/通知，未订阅 `provider_stream_event` 时
  宿主不安装流事件钩子，避免逐 token 序列化开销。
- 会话生命周期事件：`session_before_new/fork/clone/switch/tree/compact` 与
  `session_new/fork/clone/switch/tree`；RPC 通过 SessionControl.notify，
  TUI 在 `/new` `/fork` `/tree` `/compact` 与 resume 路径发送。
- provider 请求钩子：`AgentOptions::before_provider_request` +
  `Manager::intercept_provider_request`。载荷字段：`provider`/`model`/`system`/
  `messages`/`tools`/`thinking`/`effort`/`maxTokens`/`temperature`/
  `cacheRetention`；插件返回 `{payload}` 整体替换，未实现/超时保持原请求。
  仅进程外插件可改写；native 插件通过 `on_event` 观察。
- 响应观察：`after_provider_response` 在收到全部响应头、消费响应体之前发出，
  字段 `status`（HTTP 状态码）与 `headers`（小写名，重复头用 `", "` 合并）；
  429/5xx 也会触发。仅通知，不允许改写。
- 流事件观察：`provider_stream_event` 按 100ms / 1024 字符聚合文本、
  thinking 与同一工具的增量后通知；`stop`/`error` 先 flush 再立即透传。
  每个插件有独立预算（默认 500 事件/秒、2 MiB/秒），超出后丢弃并计数，
  防止慢插件阻塞宿主；退出时与 `/plugins` 面板会提示丢弃数量。
  `data.kind` 为 `textDelta`/`thinkingDelta`/`toolCallDelta`/`stop`/`error`；
  附文本、工具增量、stopReason 与 usage。暴露的是归一化事件，不是原始 SSE 帧；
  慢处理器会拖慢流消费（仅通知，不影响结果）。
- 诊断：`PluginHookRecord` + 环形缓冲；`--plugin-debug`/`PITH_PLUGIN_DEBUG`
  输出取消/改写/拒绝/错误及耗时。
- 会话结束：`Runtime` 析构时发送 `session_shutdown`；停止插件时先等待
  子进程自行退出（200ms），超时才 SIGTERM，避免丢失最后的通知。
- 会话拦截：`Manager::intercept_session_event`；进程外插件通过 `session_before`
  请求返回 `{allow:false, reason}` 取消，或返回 `{payload}` 改写（如
  `switch` 的 `path`、`tree` 的 `targetId`、`compact` 的 `instructions`）。
  超时/未实现按放行处理；native 插件 `on_event` 返回 `>0` 表示取消。
  TUI 与 RPC 均已接入：取消时 TUI 输出原因、RPC 返回错误。
- 插件 UI 纯逻辑：`tui/plugin_ui.{hpp,cpp}`（select/input 按键状态机），
  与终端解耦并由 test_tui 覆盖。
- 进程外沙箱：清单 `"sandbox": "workspace"` 时在子进程 exec 前应用
  landlock（Linux）或 sandbox-exec 包装（macOS），限制写路径；网络仍由 OS 权限决定。
  native 插件为进程内加载，不受此沙箱约束。
- RPC UI 端到端：`test_rpc` 使用阻塞输入流，验证
  `extension_ui_request` → `extension_ui_response` 的完整链路。
- TUI UI 端到端：`scripts/smoke_plugin_ui_tmux.sh`（tmux + mock provider +
  fake plugin），验证 input 提示、输入与最终回复。
- TUI 接入：`App` 设置 UI handler。
  - `confirm` 复用权限确认界面（y/N/Esc）；
  - `select` 支持 ↑/↓、Enter、Esc；可选 `multiple`（Space 多选）与
    `search`（输入过滤）；
  - `input` 支持字符输入、Backspace、Ctrl-U、Enter、Esc。
  RPC 端通过 `extension_ui_request` / `extension_ui_response` 事件转发
  （`Server::handle_ui_request`）。
- CMake target：`pith_plugin`（依赖 `pith_base`、`pith_tool_api`）。
- Runtime 集成：`--plugin <path>` / `--no-plugins`，插件工具注册到
  `ToolRegistry`，与内置/MCP 工具共用过滤与权限。

后续：

1. 插件事件接入 agent/turn/tool 事件总线。
2. `extension_ui_request/response` 接入 RPC/TUI。
3. `pith plugin list/add/remove` 子命令（已实现 list/add/remove）。
4. C ABI 动态库加载器与哈希校验（已实现）。
