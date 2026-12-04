# session：JSONL 会话树（format v3）

> 对照 pi 1.5.2 的实际落盘文件实现。目标不是"能读能写"，而是**同一份文件在 pi 与本实现之间可以互相接手**。

## 一、文件格式（实测）

第一行是 header，其余每行一条 entry：

```json
{"type":"session","version":3,"id":"<uuid>","timestamp":"2026-11-09T05:28:48.062Z","cwd":"/opt"}
{"type":"model_change","id":"b2170a90","parentId":null,"timestamp":"...","provider":"deepseek","modelId":"deepseek-flash"}
{"type":"message","id":"41d4181d","parentId":"9322b184","timestamp":"...","message":{"role":"user","content":[{"type":"text","text":"..."}],"timestamp":1763020801000}}
```

| entry type | 关键字段 | 说明 |
|---|---|---|
| `session` | `version` `id` `timestamp` `cwd` | 仅首行；`id` 为 UUID |
| `model_change` | `provider` `modelId` | 通常同时是树根 |
| `thinking_level_change` | `thinkingLevel` | 不影响消息内容 |
| `message` | `message` | 见下 |
| `compaction` | `summary` `firstKeptEntryId` `tokensBefore` `usage` | 摘要替代旧消息，原 entry 保留 |
| `custom` | `customType` `data` | 扩展状态（如在线上下文） |
| `custom_message` | `customType` `content` `display` | 注入给模型的定制消息 |
| `context_edit` | `targetId` `replacement` | 少见，按未知类型透传 |

所有 entry 共有：`id`（8 位小写 hex）、`parentId`（字符串或 `null`）、`timestamp`（ISO-8601 毫秒）。
8 位 hex 是 pi 格式的硬约束，不要自行加宽；`Session::append` 生成 id 时会对
内存索引循环重试，显式传入重复 id 则直接报错。

`message.role` 四种形态与实测字段：

| role | 字段 |
|---|---|
| `user` | `content[]`，`timestamp`（epoch ms） |
| `assistant` | `content[]`、`api`、`provider`、`model`、`usage`、`stopReason`、`responseId`、`durationMs`（可选） |
| `toolResult` | `content[]`、`toolCallId`、`toolName`、`isError`、`durationMs`（可选）、`details`（可选） |
| `system` | `content[]` |

`content[]` 元素：`text`、`thinking`（含 `thinkingSignature`）、`toolCall`（`id`/`name`/`arguments`）、`image`（`data` base64 + `mimeType`）。

## 二、树与"活跃分支"

- `parentId` 构成树；`null` 是根。pi 的写入方式是 append-only，因此父节点总在子节点之前出现，加载时据此校验，天然不可能成环。
- **活跃分支 = 文件中最后一条 entry 沿 `parentId` 回溯到根**。文件本身不存 leaf 字段。
- 回溯续写 = 追加一条 `parentId` 指向历史节点的 entry。旧分支不会被删除，仍可 `branch()` 取回。
- 跨文件 fork/clone 不归本模块管（复制文件即可）。

## 三、无损策略

两个层面的"不丢东西"：

1. **字段级别**：entry 的原始 `ordered_json` 全量保留，未识别 type / 新字段都原样在 `raw()` 里。
2. **字节级别**：`Entry` 额外保存原始行文本。原因是 JS 与 nlohmann 对浮点数的文本表示不同：
   - pi：`"cacheRead":0.000001536`
   - nlohmann：`"cacheRead":1.536e-06`

   语义相同，但重新 dump 会改变字节。保留原行后，本实现加载再导出与 pi 落盘逐字节一致（已用 67 个真实会话 / 16762 条 entry 验证）。

新增 entry 由本实现序列化，浮点格式与 pi 可能有文本差异，但 pi 解析 JSON 不受影响。

## 四、API

```cpp
#include "session/store.hpp"

// 加载（打开追加句柄） / 新建（写 header）
auto s = pi::session::Session::load(path);
auto s = pi::session::Session::create(path, cwd);

s.header();            // version/id/timestamp/cwd/raw
s.entries();           // 文件顺序
s.find(id);            // O(1)
s.children(id);        // 直接子节点，文件顺序
s.active_leaf();       // 最后一条 entry 的 id
s.branch(id);          // 根 → id
s.active_branch();     // 根 → leaf

// 追加：自动补 id / timestamp，parentId 默认挂当前 leaf
s.append_message(message_json);
s.append_model_change(provider, model_id);
s.append_thinking_level("high");
s.append_custom("my-ext", data);
s.append_compaction(summary, first_kept_entry_id, tokens_before, usage);

// 通用入口（未知类型）：draft 显式带 parentId=null 可开新根
s.append(draft);
```

约束：

- 每次 `append` 都落盘并 flush，返回后才进内存索引；崩溃只会丢最后一条。
- `append` 会使之前取得的 `Entry*` 失效（`std::deque` 元素本身稳定，但索引可能变化）。取指针后不要跨 append 持有。
- 加载时校验：header 版本必须为 3、id 唯一、parentId 必须已出现、JSON 必须合法。错误消息带路径与行号。
- 文件尾部若缺换行（崩溃残留），加载时自动补齐，避免下一条 entry 粘行。

## 五、测试

```bash
ctest --test-dir build --output-on-failure

# 可选：用本机真实 pi 会话做兼容回归
PITH_PI_SESSION_DIR=~/.pi/agent/sessions ./build/tests/test_session
```

覆盖：

- header / 树 / children / 活跃分支
- 逐字节 round-trip
- 追加 → 重载
- 同文件内分支与回溯续写
- compaction 边界校验
- 错误输入：坏 header、v4、悬空 parent、重复 id、坏 JSON、空文件
- 真实会话回归（按首行 `type=session` 过滤目录中的其他 JSONL）

## 六、与其他模块的边界

- `context` 构建请求时：取 `active_branch()`，遇到 `compaction` 用 `firstKeptEntryId` 决定保留起点。
- `agent` 只通过 `append_*` 写会话，不直接碰文件。
- provider 的 `usage` 由上层解析后塞进 message JSON，本模块不解释数值。
