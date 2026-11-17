# 工具暴露（exposure）与 tool_search 设计

> 状态：M13 MVP 已实现（2026-11-17）。默认 MCP 工具 deferred + `tool_search`；
> 激活状态尚未写入会话，resume 后需重新搜索。对齐 pi 1.5.2 的
> `ToolExposure = direct | model-only | codemode | deferred | hidden` 与
> `tool_search`，先解决“MCP 工具一多就把 schema 全部塞进请求”的问题。

## 一、问题

当前 `ToolRegistry::specs()` 把所有已注册工具都声明给模型。MCP 每个 server 的每个
工具都会进入请求；接入 3–5 个 server 后，tools 字段可能达到上万 token，并且模型
选择工具的准确率下降。

pi 的做法：

- 工具注册与“声明给模型”分离，注册表维护 **active set**；
- `direct` 注册即激活；`deferred` / `codemode` 默认不声明；
- `tool_search` 对未激活工具做检索，命中后激活，下一轮请求才声明；
- 激活状态记录在会话中，resume/fork 后仍有效。

## 二、pith 侧设计

### 2.1 类型

```cpp
enum class ToolExposure { Direct, ModelOnly, Codemode, Deferred, Hidden };

struct ToolAnnotations {
  bool read_only = false;
  bool destructive = false;
  bool idempotent = false;
  bool open_world = false;
};

class Tool {
  virtual ToolExposure exposure() const noexcept { return ToolExposure::Direct; }
  virtual std::string_view namespace_name() const noexcept { return {}; }
  virtual ToolAnnotations annotations() const noexcept { return {}; }
  // 例如 tool_search 在没有 deferred 工具时不出现在请求里。
  virtual bool available() const { return true; }
};
```

### 2.2 注册表

```cpp
class ToolRegistry {
  void add(std::shared_ptr<Tool>);      // Direct/ModelOnly 自动激活
  void retain(predicate);               // 过滤后重建 active 集合
  bool activate(std::string_view name); // 供 tool_search 调用
  bool is_active(std::string_view name) const;
  bool has_deferred() const;

  std::vector<ToolSpec> specs() const;     // active && available，发给模型
  std::vector<ToolSpec> all_specs() const; // 全部，用于 /tools 与诊断
  std::vector<Tool*> deferred_tools() const;
};
```

- `active_` 用 `std::mutex` 保护，因为 `tool_search` 在工具线程里激活，
  下一轮请求在主线程读取。
- `tools_` 与 `index_` 在启动装配后只读，不在运行期变更。
- `hidden` 既不声明也不能激活；`model-only` 声明但不可从工具内部调用。

### 2.3 MCP

`McpTool` 覆盖：

- `exposure() = Deferred`
- `namespace_name() = "mcp__<server>"`
- `annotations()` 从 MCP `annotations` 映射（后续）

因此只注册 `tool_search` 后，MCP 工具默认不进入请求。

### 2.4 tool_search

参数：

```json
{"query":"创建一个 issue","limit":8}
```

- 文档字段：name、namespace、description、schema 的 description 与属性名。
- 排序：整名匹配 > 本地名（最后一段 `__`）> name 词 > namespace > 文档词；
  同分按名称排序。
- 命中后调用 `registry.activate()`，返回：

```
Loaded 2 tool(s):
- mcp__github__create_issue: Create an issue...
- mcp__github__search_issues: Search...
```

- 没有 deferred 工具时 `available() == false`，不占用请求。
- 上限：8（默认）/20（最大）。

### 2.5 会话持久化（已实现）

激活后通过 `ToolContext::on_tools_changed` 回调写入会话 system 补丁
（`toolsAdded` / `toolsRemoved`，复用 `context::ensure_system_prompt`）。
启动时 `context::session_tool_names()` 读取当前生效工具并恢复 active 集合，
因此 resume/fork 后不需要重新搜索；服务器消失的工具会在下一轮作为
`toolsRemoved` 清理。

第二步：在 session 中写入自定义 entry（或复用 pi 的 tool change entry），
在加载分支时恢复 active 集合；需要先确认 pi 对未知 entry 的容忍度。

### 2.6 过滤与回退

- `--tools` 显式列出 `mcp__...` 时，运行时把这些工具直接激活，不要求搜索。
- `--exclude-tools` 优先，被排除的工具不进入注册表。
- 不提供 `tool_search` 的旧会话/嵌入式调用：`--no-defer-mcp-tools` 在注册时把 MCP
  工具直接激活，等价于旧的“全部声明”行为。若 `tool_search` 被过滤而仍有 deferred
  工具，运行时打印警告，避免静默不可达。

### 2.7 嵌套工具调用

`ToolContext::execute_tool(name, args, on_update)` 允许工具内部再调用工具：

- 走同一套权限、before/after hook 与 sandbox；`Sequential` 工具内使用。
- 上限：256 次 / 深度 8 / 单次参数 8 KiB / 总量 32 KiB；超限标记不完整。
- 记录写入父 toolResult 的 `nestedCalls`，不产生独立 toolResult；暂不发嵌套事件。
- 这是 codemode 的前置能力；codemode 本身仍未实现。

## 三、测试

- 注册表：Direct 自动激活、Deferred 不激活、activate/has_deferred、retain 重建。
- tool_search：整名、子串、namespace、中文查询、limit、重复激活、无结果。
- agent：deferred 工具不在 `request.tools`；搜索后下一轮出现；`on_tools_changed` 回调。
- 嵌套调用：记录名称/状态/耗时，递归深度超限时 `complete=false`。
- transcript：`session_tool_names()` 在重载后恢复激活集合。
- MCP：fake server 的 MCP 工具默认 deferred、resource 工具保持 direct；`tool_search` 后可调用。

## 四、验收

- 3 个 MCP server / 50 个工具：首轮请求 tools 字段 token 下降 ≥ 70%。
- 模型能用自然语言 query 找到目标工具并完成调用。
- `--tools mcp__x` 与 `--no-builtin-tools` 场景不丢工具。
