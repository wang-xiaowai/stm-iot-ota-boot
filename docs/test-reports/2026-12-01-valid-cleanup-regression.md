# VALID 后升级请求残留的恢复修复

## 行为

- 只有最新有效事务为 VALID，且当前 App 完整校验通过、版本/总长/payload CRC 与事务一致，才能收尾。
- C3 INFO 与已提交 App 一致：清除请求，再跳 App。
- C3 初始化失败、无响应或无可用缓存：若满足上述本地验证条件，同样允许收尾。
- C3 返回新版本：继续原有升级流程，历史 VALID 不会屏蔽新升级。
- 无有效事务、镜像损坏、摘要不匹配及 WRITING/VERIFYING 保持原有安全约束；清请求失败不跳转。
- 请求页只有魔数，无法区分残留请求与一次新的人工请求。因此，本地 VALID 与 App 匹配但 C3 不可用时，新的人工请求也会被清理并返回当前 App；不会进入破坏性写入。

## 验证

- Keil Target 1 / ARMCC 5.06 update 5：0 error、0 warning。
- 原有 Python 单元测试 46 项通过。
- 新增 Cortex-M3 仿真回归覆盖 17 个分支：同包收尾、查询失败、传输初始化失败、新版本升级、无事务、事务版本/长度/CRC 不匹配、损坏 App、WRITING/VERIFYING 无缓存、清请求失败、低版本拒绝、WRITING 下载、VERIFYING 提交、首次升级，以及版本不匹配且无缓存。

仿真测试从当前 User/main.c 提取实际的 transaction_is_unfinished、app_matches_valid_transaction 和 run_c3_upgrade 函数，经 ArmClang 编译后由 Unicorn 执行。Flash、传输、事务存储和 App 完整性检查使用桩函数，因此该测试验证控制流及调用副作用，不代替物理断电、Flash 擦写或真实 CRC 的板上测试。新版本分支在开始下载时由桩函数终止，用于确认能进入升级而不会直接跳回旧 App。

运行仿真回归需要可选依赖 unicorn，以及 KEIL_ARMCLANG、KEIL_ARMLINK 两个环境变量（对应工具的绝对路径）：

```powershell
python -m unittest discover -s tests -v
```

缺少这些可选工具时只跳过仿真回归，原有 46 项 Python 测试仍可运行。本次依赖放在系统临时目录，没有安装到全局 Python 环境。

本次未烧录设备，未执行新增掉电窗口的真机验收。
