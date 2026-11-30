# 本地救援 END 一致性与重试修复

## 2. 实际固件与 START 声明一致

END 必须具有合法帧长，当前会话总长在 App 区范围内且数据已全部接收，同时能加载有效事务。事务保存成功 START 声明的版本和总长。

提交校验状态前核对：事务总长等于当前会话总长、实际包头版本等于事务版本、实际 payload 长度等于会话总长减去包头长度。随后仍校验整包 CRC、包头、payload CRC 及向量表。不能通过 START 宣称高版本、实际发送另一份合法低版本包来绕过检查；尾部附加数据也不能伪装成 START 声明的完整包。

## 3. 按最新事务状态处理 END 重试

- WRITING：先提交 VERIFYING，成功后同步本地状态，再执行镜像校验。
- VERIFYING：直接重新校验；成功后追加 VALID。
- VALID：重新核对会话身份、整包 CRC 与 App 有效性，只重试清请求和跳转，不重复追加状态。
- 未知状态、无事务、数据不完整或身份不符均回 NACK；提交和清请求失败均回 NACK，等待后续 END 重试。

本次修改针对 Boot 仍在运行时再次收到 END 的处理。成功跳入 App 后 Boot 已不再接收该命令，不能承诺此时重发 END 仍有 ACK。PC 发送工具原有策略未修改：超时会重试，收到 END NACK 则结束本次发送。本次也未修改救援 START 中 payload CRC 暂存 0 的事务格式。

## 验证

- 新增 20 个 Cortex-M3 场景，分别覆盖上述一致性检查和状态重试。
- 测试提取实际 process_rescue_end()、app_image_is_valid()、Flash 小端读取及 flash_calc_crc() 执行。镜像具有实际包头、CRC 和向量表；镜像有效性不是固定返回成功的桩函数。
- 事务桩限制 WRITING→VERIFYING→VALID 转换，并注入 VERIFYING/VALID 提交失败、清请求失败。检查状态、追加次数、ACK/NACK、清请求及跳转次数。
- 用修复前 END 逻辑执行相同检查，检出 15 个失败场景，包含版本不匹配和失败重试。
- 完整套件 51 项全部通过。Keil Target 1 / ARMCC 5.06 update 5：0 error、0 warning。
- 仿真不代替硬件 Flash 操作或实际串口，本次未烧录设备。
