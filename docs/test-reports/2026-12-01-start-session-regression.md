# START 接受前保留原救援会话

## 修改

START 的新包总长度和固件版本先解析到 requested_total_length、requested_firmware_version。帧长、包长、版本检查及 ota_transaction_start() 均成功后，才更新 total_len、write_add、expected_seq、last_written_block_length，并调用 flash_write_begin() 和 ACK。

被拒绝的 START 不修改上述 RAM 会话字段，也不调用 flash_write_begin()。因此原会话的上一块仍能重发，后续数据仍能按原来的长度和序号接收。事务页写入策略保持原样；这里不承诺事务建立失败时，旧 Flash 事务记录仍然保留。

## 验证

- 新增 8 个 Cortex-M3 仿真场景：START 帧长错误、包长过小、包长过大、同版本、低版本、事务建立失败、成功后统一切换会话、拒绝后重发旧块并继续旧会话。
- 测试检查四个会话字段、事务建立和 flash_write_begin() 调用次数，以及 ACK/NACK 和数据写入次数。事务桩还在建立新事务时检查原会话尚未被修改。
- 修改前，上述回归有 7 个场景失败；修改后全部通过。
- 完整测试套件 49 项全部通过，包含此前 17 个 VALID 收尾场景和 19 个 DATA 重发场景。
- Keil Target 1 / ARMCC 5.06 update 5：0 error、0 warning。

仿真提取实际 main.c 控制流执行，Flash、事务存储与串口应答为硬件桩。本次未烧录设备，未做新的真机或断电验收。
