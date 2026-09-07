# STM32 单 App 区掉电安全 OTA 实施计划

> 前置设计：`docs/superpowers/specs/2026-09-06-esp32c3-cloud-ota-single-app-design.md`

## 本阶段目标

本阶段先不修改 ESP32-C3。由电脑上的 Python 程序模拟 C3 缓存端，Boot 通过串口
主动查询固件信息并按 offset 拉取数据。目标是独立验证最危险的两部分：STM32
唯一 App 区写入顺序，以及升级过程中断电后的恢复行为。

## 为什么不能继续沿用“电脑主动推送”

最终系统里是 STM32 Boot 主动向 C3 要数据，C3 只回答指定 offset 的一小块。
若仍让电脑连续推送整包，以下问题都无法提前暴露：

- 请求丢失或响应重复时，双方是否还能对齐同一个 offset。
- Boot 重启后，能否重新查询同一版本并从头恢复。
- C3 是否会因连续发送过快而淹没 STM32 的接收缓冲区。
- 二进制数据中恰好出现 `\r\n` 或 `OK` 时，Boot 会不会误当成文本结束。

## 任务 1：协议常量与纯算法测试

新增文件：

- `User/ota_transport_protocol.h`
- `tools/stmota_protocol.py`
- `tests/test_stmota_protocol.py`

实现并测试：

- `AT+STMOTAINFO?` 信息响应格式。
- `AT+STMOTAREAD=<request_id>,<offset>,<length>` 请求格式。
- 文本头之后严格跟随指定长度的二进制数据。
- CRC-16/CCITT-FALSE：多项式 `0x1021`、初值 `0xFFFF`。
- request_id、offset、length、加法溢出和固件边界检查。
- 二进制数据中包含 `0x00`、`\r\n`、`OK` 时仍能正确解析。

通过条件：Python 单元测试覆盖正常、截断、错误 CRC、错误 offset 和超长请求。

## 任务 2：Python 模拟 C3 缓存端

新增文件：

- `tools/stmota_mock_c3.py`

行为：

- 启动时先使用现有打包模块校验完整 STM32 固件包。
- 打开指定串口，等待 Boot 发出 STMOTA 命令。
- INFO 返回协议版本、target ID、版本、总长度、payload CRC 和建议块大小。
- READ 只返回请求区间，重复请求同一 offset 时返回完全相同的数据。
- 支持命令行故障注入：丢弃一次响应、破坏一次块 CRC、在指定 offset 停止。
- 日志不得打印固件二进制或任何网络凭据，只打印 request_id、offset 和长度。

## 任务 3：Flash 事务记录

新增文件：

- `User/ota_transaction.h`
- `User/ota_transaction.c`

事务页为 `0x08003800 ~ 0x08003BFF`。采用 32 字节定长、追加式记录：

| 偏移 | 字段 | 说明 |
|---:|---|---|
| 0 | magic(u32) | 事务记录身份 |
| 4 | schema(u16) | 记录格式版本 |
| 6 | state(u16) | WRITING / VERIFYING / VALID |
| 8 | sequence(u32) | 页内单调递增序号 |
| 12 | firmware_version(u32) | 目标版本 |
| 16 | total_size(u32) | 固件头加 payload 的总长度 |
| 20 | payload_crc32(u32) | 与固件头一致 |
| 24 | record_crc32(u32) | 覆盖偏移 0~23 |
| 28 | commit(u32) | 最后写入；存在才承认整条记录 |

关键规则：

- 开始新升级时，只有在旧 App 尚未被破坏前才允许擦除事务页。
- WRITING 记录完整提交后，才允许擦除任何 App 页。
- 状态转换只向下一个空槽追加，不擦除旧 WRITING 记录。
- 新记录写一半断电时，重启仍能找到上一条已提交记录。
- 最新有效状态为 WRITING/VERIFYING 时绝不跳转 App。
- VALID 后 App 已完整校验，此时即使后续清理状态页断电，也仍可依据固件头重新判断。

为记录编码、CRC 和撕裂写扫描逻辑增加可在电脑运行的镜像测试。

## 任务 4：Boot 主动拉取状态机

新增或修改：

- `User/ota_transport.c/.h`
- `User/main.c`
- `Hardware/usart.c/.h`
- `User/flash.c/.h`
- `project.uvprojx`

第一轮真机测试暂时复用 USART1/COM4，但代码必须把“本地救援串口”和“C3
传输串口”封装为两个语义角色，不能把 USART1 写死在协议解析函数中。等 C3
自定义固件可用后，仅把 C3 角色切换为 USART2(PA2/PA3)，本地 USART1 救援保留。

启动规则：

1. 没有升级请求、没有未完成事务且 App 有效：直接跳 App。
2. 有请求但尚未进入 WRITING：先查询模拟 C3；不可用时不破坏旧 App。
3. INFO 的 target、版本、长度或 CRC 不符：拒绝进入 WRITING。
4. 可靠提交 WRITING 后：进入不可回退阶段，失败时留在 Boot 重试或走本地救援。

## 任务 5：第一页最后写

固件包从 `0x08004000` 开始，每页 1KB。写入顺序固定为：

```text
offset 0x400 -> 文件末尾
offset 0x000 -> 0x3FF
```

原因：第 0 页包含固件 magic、长度、CRC 和 App 向量表。把它留到最后，可以让
传输中途的 Flash 不呈现“看似完整的新固件头”。即使第一页最后写到一半断电，
事务状态仍为 WRITING/VERIFYING，Boot 也不得跳转。

每块初始为 256 字节；Boot 每次只在收到匹配的 request_id、offset、length 和
CRC16 后写入。超时或 CRC 错误重试同一 offset，最多 3 次。

## 任务 6：完整回读与提交

全部数据写完后追加 VERIFYING 记录，然后从 STM32 Flash 回读并检查：

- header magic、schema、target 和 header CRC。
- firmware version、payload size 和 INFO 一致。
- MSP、Reset_Handler 和 payload 地址范围。
- payload CRC32。

全部通过后追加 VALID，清除升级请求并跳转 App。任何失败都保留不可启动状态，
不得为了“先跑起来”而清除 WRITING 记录。

## 任务 7：真机故障矩阵

至少验证：

- 正常 INFO + 全部块 + VERIFYING + VALID。
- INFO target、版本、长度、CRC 分别错误。
- 单块超时一次后重试成功。
- 单块 CRC 错误一次后重试成功。
- 重复响应和错误 offset 被拒绝。
- 在写第二页、中间页、第一页和 VALID 提交前分别复位。
- 每次重启都不进入残缺 App，并可由同一缓存重新完成升级。
- C3/模拟端永久不可用时，本地 USART1 救援仍能恢复。

## 构建与下载约束

- 每次修改 Boot 后必须完整重编译并读取最新 map。
- Boot 的 Load Region 最大值必须始终为 `0x3800`。
- J-Link Commander 不得直接 `loadfile project.axf`。必须先用 ARMCC `fromelf
  --bin` 生成完整 Flash 装载镜像，再 `loadbin ..., 0x08000000`。
- 新增 C 代码需要充分中文注释，至少解释状态转换、Flash 单向写约束、超时和
  “为什么第一页最后写”，不能只把语句翻译成中文。

## 本阶段完成条件

- 正常升级和故障矩阵全部有可重复日志。
- 任意测试断电点均不跳入残缺 App。
- 不需要重新烧录 Boot 即可从模拟 C3 或本地救援恢复。
- Boot 0 error、0 warning，map 未越过 `0x08003800`。
- 完成后再进入 ESP-AT 源码、分区表、HTTPS 缓存和真实 C3 集成。

