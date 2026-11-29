# extensions：JSON 扩展

> 与原生 pi 的 TypeScript 扩展不同，pith 用外部命令实现可扩展能力：
> 自定义工具、斜杠命令、before/after tool hooks。目标是低成本打开脚本生态，
> 而不是复刻 pi 的 127 个事件与 UI 扩展 API。

## 一、来源

1. `~/.pith/extensions/*.json`
2. `<cwd>/.pith/extensions/*.json`（需要项目 trust）
3. `--extension <file|dir>`（可重复；`--no-extensions` 仍会加载显式路径）
4. `settings.json` 的 `"extensions": ["path", ...]`

`--no-extensions/-ne` 关闭目录发现；`--extension/-e` 追加显式清单。

## 二、清单格式

```json
{
  "name": "demo",
  "tools": [
    {
      "name": "ext_echo",
      "description": "Echo arguments as JSON",
      "parameters": {
        "type": "object",
        "properties": {"x": {"type": "integer"}},
        "required": ["x"]
      },
      "command": "cat \"$PITH_TOOL_ARGS_FILE\"",
      "timeoutSeconds": 30
    }
  ],
  "commands": [
    {
      "name": "demo",
      "description": "Demo command",
      "prompt": "请只回复：DEMO-EXT $@"
    }
  ],
  "hooks": {
    "beforeTool": "if [ \"$PITH_TOOL_NAME\" = \"bash\" ]; then echo BLOCKED; exit 2; fi",
    "afterTool": "echo \"$PITH_TOOL_NAME\" >> /tmp/pith-tools.log"
  }
}
```

- 同名工具/命令由后加载的扩展覆盖。
- `parameters` 缺省为空 object schema。
- `commands.prompt` 支持 `$1`…`$N`、`$@`、`${N:-default}`。

## 三、工具协议

扩展工具执行时通过环境变量接收上下文：

| 变量 | 内容 |
|---|---|
| `PITH_TOOL_NAME` | 工具名 |
| `PITH_TOOL_ARGS_FILE` | 参数 JSON 文件路径 |

- 命令通过 `bash -c` 执行。
- stdout 作为工具文本结果；stderr 合并到输出。
- 非 0 退出码标记 `isError=true`。
- `timeoutSeconds` 缺省不超时；最大受 bash 工具限制。

## 四、Hooks

| hook | 环境变量 | 行为 |
|---|---|---|
| `beforeTool` | `PITH_HOOK=before_tool`、工具名、参数文件 | exit 0 放行；exit 2 拒绝并把 stdout 作为拒绝原因；其他错误也拒绝 |
| `afterTool` | 额外 `PITH_TOOL_RESULT_FILE` | 工具执行后调用；stdout/exit 忽略 |

- 多个扩展的 hook 按加载顺序执行。
- before hook 拒绝时不执行工具，也不调用 after hook。
- hook 运行在项目 cwd，超时 30s。
- `--sandbox workspace` 下 hook 命令继承工作区写边界（读取与网络不受限）。

## 五、Trust

- `.pith/extensions` 与其他项目资源一样受 trust 门控；`--inherit-pi-resources` 不继承 pi 的 TS extensions。
- 未信任时跳过项目扩展并打印警告；使用 `--approve` 或 TUI `/trust` 后重启。
- 全局 `~/.pith/extensions` 不受项目 trust 影响。

## 六、限制

- 不支持 TypeScript/JS 模块，也不支持 pi 的 extension API、UI 组件、自定义 provider。
- 没有事件总线（127 事件）、工具流式更新、权限系统。
- 扩展工具不能嵌套调用 agent 工具。
- hook 失败只影响工具结果，不写结构化审计日志。
- 扩展清单不做签名/校验；只应加载可信来源。
