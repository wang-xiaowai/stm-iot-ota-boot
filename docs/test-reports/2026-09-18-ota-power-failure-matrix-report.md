# STM32 OTA 异常与断电测试矩阵报告

- 日期：2026-09-18
- STM32 Boot 仓库：`D:\jieli_project\boot`
- STM32 App 仓库：`D:\jieli_project\bootloader_ac6_test`
- ESP-AT 仓库：`D:\jieli_project\esp-at-c3-stmota`
- 硬件：STM32F103C8、ESP32-C3、J-Link S/N 20090928
- 正式链路：STM32 USART2 PA2/PA3 ↔ ESP32-C3 IO6/IO7
- 本地测试入口：STM32 USART1，经 CH340 的 COM4
- ESP32-C3 下载口：COM6

## 1. 结论

M01 至 M12 均通过。进入 WRITING 或 VERIFYING 后发生复位、串口不可用、缓存摘要
变化、App 数据损坏和真实物理断电时，Boot 均未跳转残缺 App。摘要一致的 ESP 缓存
恢复后均能完成下载、校验、提交 VALID、清除 OTA 请求并进入 App。

测试起点实际为 App v13，而设计文档以 v12 为示例基线。原因是现场 PC 本地救援工具
当时的 `VERSION` 已为 13。后续测试版本顺延，但测试变量和判定条件不变。最终设备运行
正式 Boot 和 App v25。

## 2. 构建与自动测试

| 项目 | 结果 |
|---|---|
| Boot，ARMCC 5.06u6 | 0 error，0 warning；Code 8342，RO 278，RW 100，ZI 2660 |
| App，ArmClang 6.23 | 0 error，0 warning；payload 41368 字节 |
| ESP-AT | 构建成功；`esp-at.bin` 1801808 字节；剩余约 96.4 KiB |
| Python 单元测试 | 46 项全部通过 |

Keil 另有一条“ARMCC5 不支持 User Based Licensing”的工具链配置提示，但工程构建结果
明确为 0 warning；该提示不属于源码编译告警。

最终正式镜像：

| 文件 | SHA-256 |
|---|---|
| `Objects/bootloader.bin` | `EE88D54D003D1F3EB80B59DD8EEC2A1CF7B5333DF24FB355B8F89137FA043E88` |
| App payload | `4C45CF5FE692F802EF0C0D9CBEE1003C1A0D704C20B8DE4A22D7B1DCA7BB7A31` |
| ESP-AT 4 MiB factory | `6BA2BE9047778CCDB4163112B67FB0B15E986B8CC1E35D7FF6F8C38BDCCEE440` |

重建后的正式 Boot 与测试前冻结的正式 Boot 逐字节 SHA-256 相同，证明诊断停点和串口桥
均已从最终构建关闭。

## 3. 测试结果

| 编号 | 实际操作与关键证据 | 结果 |
|---|---|---|
| M01 无缓存 | 擦除 ESP STMOTA 缓存后触发请求；事务和 App v13 未变化，请求魔数保留，PC/VTOR 位于 Boot，进入 COM4 本地救援等待 | 通过 |
| M02 ESP 无响应 | ESP 保持 ROM 下载模式后触发；未建立 WRITING，App v13 完整，请求保留，Boot 进入救援等待；恢复 ESP 后可重试 | 通过 |
| M03 同版本 | 缓存版本 13，当前 App v13；Boot 在写 App 前拒绝，事务、请求和 App 均未被破坏 | 通过 |
| M04 低版本 | 缓存合法 v12，当前 App v13；Boot 拒绝降级，App 未擦除 | 通过 |
| M05 WRITING 提交后复位 | v14 的 WRITING 记录已提交，诊断标记 `0x46500001`，App 仍为 v13；正式 Boot 重启后恢复为 v14 | 通过 |
| M06 写入中途复位 | v15 写完 4 个非首页面后标记 `0x46500002`，事务为 WRITING/v15，App 包头仍为 v14；重启后从同一缓存恢复为 v15 | 通过 |
| M07 写入中途链路不可用 | v17 处于 WRITING 时让 ESP 保持 ROM 模式；Boot 保留事务和请求，App 仍为 v16且不跳转；ESP 硬复位后恢复为 v17 | 通过 |
| M08 缓存摘要不匹配 | 未完成事务为 v18，ESP 缓存替换为 v19；Boot 停留在自身代码区，保留 v18 事务与请求，App 仍为 v17；放回 v18 后恢复成功 | 通过 |
| M09 VERIFYING 后复位 | v19 完整写入，记录 WRITING、VERIFYING，标记 `0x46500003`；正式 Boot 重启后追加 VALID、清请求并进入 v19 App | 通过 |
| M10 VERIFYING 镜像损坏 | v20 处于 VERIFYING 后，将 `0x08005000` 所在 Flash 页擦除并写入 `A5A5A5A5`；正式 Boot 检出不一致并重新下载。恢复后该处 16 字节与包内容完全一致 | 通过 |
| M11 连续升级 | 正式路径连续完成 v20→v21→v22；每次版本、CRC、VTOR 和请求页均正确，CFSR/HFSR 为 0 | 通过 |
| M12 正式 Boot 真实断电 | 先用 v23 验证真实掉电可保持 WRITING 现场；随后关闭全部停点，以正式 Boot 启动 v25，用户在升级期间真实断开 STM32 电源并重新上电；最终得到 WRITING→VERIFYING→VALID 三条 v25 记录 | 通过 |

## 4. 最终真机状态

- App 包头版本：25（`0x00000019`）
- payload 长度：41368（`0x0000A198`）
- payload CRC32：`0x925C5995`
- 事务总包长度：41624（`0x0000A298`）
- 事务状态序列：WRITING/0、VERIFYING/1、VALID/2
- OTA 请求页：全 `0xFF`
- VTOR：`0x08004100`
- PC：App 地址范围内（最终采样 `0x08007CAE`）
- IPSR：0
- CFSR：0
- HFSR：0
- App 初始 MSP：`0x20000C28`
- App Reset_Handler：`0x08004201`

## 5. 本阶段代码与工具补强

1. Boot 增加三个仅测试构建启用的编译期停点：WRITING 已提交、写入中段、
   VERIFYING 已提交；正式默认值为关闭。
2. 增加临时 USART1↔USART2 桥接诊断模式，用 COM4 对 ESP 正式链路上传和回读缓存；
   正式默认值为关闭。
3. `stmota_upload.py` 增加 `--package`，明确区分原始 App payload 与已经带 256 字节头
   的完整 OTA 包，避免二次封装。
4. 为完整包输入增加单元测试，最终测试总数为 46。

M03 最初曾把完整 v13 包误作为 `--bin` 输入，形成合法但嵌套的外层 v13 包。该用例仍在
写入前因同版本被正确拒绝，没有影响 App；随后新增 `--package` 并用 M04 及以后所有用例
验证了正确的完整包路径。

## 6. 尚未覆盖的边界

- 测试版本复用同一份 App payload，只改变合法包头版本；尚未用不同业务代码 payload
  做同样矩阵。
- M07 通过让 ESP 进入 ROM 模式模拟电气链路无响应，未物理拔开 PA2/PA3。
- 正式 Boot 的真实随机断电完成 1 次；尚未做多次随机点统计、棕断或电压缓降测试。
- 本报告以 J-Link 的运行地址、向量表和 Fault 寄存器确认 App 正常运行；屏幕显示和云端
  业务交互仍需作为下一阶段整机验收项观察。

## 7. 下一阶段建议

进入“ESP32-C3 从 HTTPS 下载单个完整 OTA 包”设计与实现。继续沿用本阶段已经验证的
包格式、STMOTA 缓存摘要和 STM32 事务恢复机制，不改变 STM32 Boot 的安全边界。
