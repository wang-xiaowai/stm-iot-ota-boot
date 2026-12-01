# C3 按键升级 v17 到 v18 真机验证

日期：2026-12-01。Boot 基于模块分离后的代码，J-Link S/N 20090928，STM32F103C8，USART2 PA2/PA3 连接 ESP AT 串口。

## 初始现场与结论边界

- 板上 Boot 与当前 AXF 导出的 9100 字节镜像完全一致，排除了烧入旧 Boot。
- 初始 PC=0x0800137A，位于 IAP 等待循环；IPSR=0，CFSR/HFSR=0。
- 请求页为 A5A5A5A5；事务是 WRITING/v18，总长 41568，payload CRC 为 0。
- App 包头版本已是 18，包头 CRC 正确；payload 期望 CRC 为 B4CEF3D5，实际为 0706B732，因此是未完成镜像。
- 用户确认曾故意在 IAP 过程中掉电。IAP 先写包头，中途掉电不能保证仍保留完整 v17。
- 从 STM32 实际调用 INFO 查询成功：ESP 缓存 v18，总长 41568，payload CRC B4CEF3D5，块长 256。
- 受控复位并在 C3 拒绝点设置硬件断点，PC=0x08000FC4，比较值为事务 CRC=0、缓存 CRC=B4CEF3D5。该现场按摘要不匹配返回 IAP，符合当前恢复约束。
- 早期按键失败的现场已被后续 IAP 改写，不能将其原因直接等同于本次观测到的半包事务拒绝。

初始 Flash 和 RAM 均已保存至忽略目录 test-artifacts/2026-12-01-c3-investigation。临时 INFO 调用的返回断点产生过调试异常上下文，随后通过受控复位清除；这不是初始固件故障。查询及该复位前后完整 Flash 逐字节相同。

## 恢复完整 v17 基线

用户明确允许后，使用当前 App payload 封装版本 17，通过现有 COM4 IAP 写入，不修改 Boot 或 ESP 缓存。

- START、163 个 DATA、END 全部收到 ACK。
- 完整包 41568 字节，payload 41312 字节，payload CRC=B4CEF3D5。
- 写入包与准备的 v17 包逐字节一致。
- 事务完整经历 WRITING/VERIFYING/VALID，版本为 17；请求页清空。
- PC 已进入 App，VTOR=0x08004100，CFSR/HFSR=0。

## 用户按键触发 C3 升级

仅设置硬件断点，不烧录诊断 Boot。用户短按一次升级键，未启动 PC IAP 发送器。

1. INFO 返回处 PC=0x08000F74，查询成功。事务仍是 VALID/v17/CRC=0，ESP 信息为 v18/41568/B4CEF3D5，证明历史 IAP VALID 不阻止新版本 C3 升级。
2. 放行下载后，C3 返回处 PC=0x08000F78，R0=1；事务已提交 WRITING、VERIFYING、VALID 三条 v18 记录，CRC 均为 B4CEF3D5。
3. 清除全部测试断点并放行主流程，确认请求清除并进入 App。

## 最终状态

- App 版本 18，完整包 41568 字节，payload CRC=B4CEF3D5。
- 从 Flash 读取的完整包与本地预期 v18 包逐字节一致，包 SHA-256：3e370d1ed4e96d1bd63ceed2a96f1db0e2dd8308e1390c5cb98dfd1aa3dd4dc4。
- 事务为 WRITING/0、VERIFYING/1、VALID/2，版本均为 18，CRC 均为 B4CEF3D5。
- 请求页为 FFFFFFFF；VTOR=0x08004100；最终 PC=0x08008B5C，位于 App；IPSR=0，CFSR/HFSR=0。
- 用户确认屏幕和基本业务正常。
- Boot 区与初始备份逐字节相同，未修改 Boot 源码、未重烧 Boot、未改 ESP 缓存。调试连接已退出，硬件断点已清除。

本次证明完整 v17 基线下，用户按键触发的 ESP 缓存拉取、写入、校验、事务提交和 App 启动链路可以成功。测试期间在 INFO 和返回处暂停过，不等同于无调试器的长时间压力或随机断电验收；首次失败原因仍受证据缺失限制。
