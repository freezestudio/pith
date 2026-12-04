# Windows 沙箱方案评估（P2）

> 结论先行：**AppContainer + 工作区 ACL 已落地为 Windows `workspace`
> 沙箱实验后端（bash 与插件宿主）**。工作区外写入由 OS 拒绝；PowerShell 在容器内拿不到初始
> cwd，因此沙箱 shell 使用 cmd。插件宿主同样使用 AppContainer。
> write-restricted token 因标准用户缺少令牌权限不可行。

## 1. 现状

| 层 | 行为 |
|---|---|
| `write` / `edit` | 写入前 `weakly_canonical` + 工作区前缀校验；越界拒绝 |
| `bash` | Windows `workspace` 模式经 AppContainer 启动，工作区外写入由 OS 拒绝 |
| 插件宿主 | 同上；经 AppContainer 启动，插件目录/命令/脚本授予只读执行 |
| `doctor` | `[sandbox]` 明确 `warn: 没有 OS 级写沙箱` |

`platform::write_sandbox_backend()` 在 Windows 返回 `appcontainer`（若
profile 可创建），否则 `unavailable`。

## 2. 候选方案

### A. write-restricted token + 工作区 ACL

思路：

1. `CreateRestrictedToken(..., WRITE_RESTRICTED, ...)`；
2. 给工作区 ACE 授权 restricting SID；
3. 用受限令牌启动子进程。

阻断点：标准用户令牌通常没有
`SeAssignPrimaryTokenPrivilege` / `SeImpersonatePrivilege`，而
`CreateProcessAsUser` / `CreateProcessWithTokenW` 需要其中之一。
实机 `whoami /priv` 只包含：

```text
SeShutdownPrivilege
SeChangeNotifyPrivilege
SeUndockPrivilege
SeIncreaseWorkingSetPrivilege
SeTimeZonePrivilege
```

因此该方案不能作为普通用户的默认后端。

### B. AppContainer + 工作区 ACL

思路：

1. 用 AppContainer SID 创建进程（`PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES`）；
2. 给工作区授予该 SID 写权限；
3. 给 `TEMP` 指向工作区内目录；
4. 按需授予 `internetClient` 能力。

优点：不需要令牌特权，隔离强度高。

风险：

- 需要保证 PowerShell/Git/Node 等工具链及其 DLL 对 AppContainer 可读；
- 用户目录下的工具（如 `pwsh`）通常没有 `ALL APPLICATION PACKAGES` 读权限；
- 构建工具、包管理器、缓存目录可能大量失败；
- 需要 `CreateAppContainerProfile` 与 ACL 授权，失败路径必须 fail closed。

结论：已作为 `sandbox=workspace` 的 Windows bash 后端落地；PowerShell 的
初始 cwd 问题通过改用 cmd 规避；插件宿主已接入 AppContainer。

### C. 低完整性级别（Low IL）

思路：把子进程令牌降到 Low IL，再给工作区设置 Low IL 写标签。

阻断点：设置 SACL/完整性标签通常需要 `SeSecurityPrivilege`，标准用户同样
不可用；且 Low IL 下大量开发工具无法运行。

### D. Job Object / 应用层 guard

Job Object 只限制进程生命周期、内存、CPU，不限制文件写入。
应用层 guard 只能约束 pith 自己的文件工具，不能约束 `bash` 子进程。

## 3. 已落地

1. `platform::AppContainer`：
   - `CreateAppContainerProfile` / `DeriveAppContainerSidFromAppContainerName`
   - 工作区追加 AppContainer SID 的 `FILE_ALL_ACCESS` ACE（含继承）
   - 通过 `PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES` 启动子进程
   - 附加 `internetClient` capability
2. `ChildProcess::SpawnOptions::sandbox_root` 触发 AppContainer 启动。
3. bash `workspace` 模式使用 AppContainer + cmd shell。
4. `doctor` 报告 `appcontainer`；插件目录/命令/脚本授予只读执行。
5. `pith sandbox status` 查看后端；`pith sandbox cleanup` 删除当前用户
   profile；`pith sandbox revoke <path>` 移除路径上的 ACL；卸载脚本会自动清理。
6. `PITH_SANDBOX_READ_PATHS`（`;` 分隔）可给用户目录下的 node/python/pwsh
   等工具追加只读/执行授权，并自动把目录加入沙箱内 PATH；不要指向家目录或
   其祖先目录（会触发整棵树 ACL 传播并可能卡住，程序会直接拒绝）。
   绝对路径可能因祖先目录 traverse 失败，优先用 `node` / `python` 命令名。
7. `pith sandbox exec <command>` 在当前工作区的沙箱内执行命令，便于验证
   工具兼容性；CLI 冒烟覆盖工作区内写入成功、工作区外写入被拒绝。

## 4. 工具兼容性（实测）

| 工具 | 结果 | 说明 |
|---|---|---|
| cmd 内建命令 | ✅ | 沙箱 shell 使用 cmd |
| git | ✅ | `Program Files\Git` 可读 |
| node（user AppData） | ⚠️ | 默认不可读；`PITH_SANDBOX_READ_PATHS` 指向 node 目录后可运行 |
| 网络（curl） | ✅ | `internetClient` capability；实测 example.com 返回 200 |
| Python（user tools） | ⚠️ | 需 read path；目录会自动加入 PATH，使用 `python` 命令可运行 |
| Windows PowerShell 5.1 | ⚠️ | 能启动但 cwd 为 `C:\` |
| pwsh 7（user AppData） | ⚠️ | 加 read path 可启动；cwd 仍为 `C:\`，相对路径不可用 |

## 5. 已知限制

- PowerShell 在 AppContainer 内无法取得初始 cwd（父目录缺少 traverse），
  会把 cwd 退回 `C:\`；因此沙箱 shell 使用 cmd。
- 已尝试给 user profile 祖先目录授予 traverse/RX，但 `icacls` 在
  `AppData\Local` 等目录会长时间阻塞，且 PowerShell 仍把 cwd 解析为
  `C:\`，该方案不采用。
- AppContainer 的 TEMP/TMP 指向容器自己的 `AC\Temp`，不是工作区；
  `TMPDIR` 仍指向工作区。
- profile 名带当前用户 SID 哈希，避免同机不同用户共享 AppContainer SID。
- 插件宿主已支持：插件目录、命令与脚本文件授予只读执行。
- 插件依赖的第三方 native 库若在用户目录，可能仍需额外只读授权。
- 某些依赖用户目录配置的工具在沙箱内可能失败，属预期降级。

## 6. 验收标准

- `sandbox=workspace` 时，工作区外写入必须失败；已由 `test_tool` 覆盖；
- 工作区内 bash 写入成功、`git`/`node` 可执行；
- `doctor` 明确报告 backend；
- 插件与不兼容工具明确报错，不静默放行。
