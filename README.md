# STM32 Bootloader：固件升级与断电恢复

基于 **STM32F103C8 + ESP32-C3** 的单 App 区升级方案。本仓库负责启动校验、从 ESP 缓存拉取固件、升级事务恢复和 PC 串口救援，并提供固件打包、上传、模拟器及回归测试工具。

配套业务 App 见 [stm-iot-ota](https://github.com/wang-xiaowai/stm-iot-ota)。App 负责显示、传感器、联网业务及升级请求；ESP32-C3 运行增加了 `AT+STMOTA*` 命令的定制 ESP-AT 固件，负责缓存完整升级包。

## 整体流程

```text
PC 上传完整固件包 → ESP32-C3 缓存并校验
                              ↓
App 写升级请求 → STM32 复位 → Boot 查询缓存 → 分块写 App → 校验 → 启动 App
                              ↓ 失败时
                         PC 本地串口救援
```

Boot 与 App 为两个独立的 Keil 工程。Boot 工程文件为 [project.uvprojx](project.uvprojx)，业务 App 不在本仓库中。

### Boot 模块分工

| 模块 | 职责 |
|---|---|
| [main.c](User/main.c) | 启动分流，C3 成功后清请求并启动；失败进入 IAP |
| [c3_upgrade.c](User/c3_upgrade.c) | 只查询、拉取和校验 ESP 固件，返回结果，不清请求、不跳 App |
| [iap_upgrade.c](User/iap_upgrade.c) | 独立等待 PC 的 START/DATA/END，持有本地会话并完成收尾 |
| [boot_image.c](User/boot_image.c) | 共用镜像校验和跳转 |
| [ota_progress.c](User/ota_progress.c) | C3 页完成日志、恢复进度与最终 VALID |
| [ota_progress_stm32.c](User/ota_progress_stm32.c) | 进度模块的 STM32 Flash 适配 |
| [ota_transaction.c](User/ota_transaction.c) | IAP 事务和旧格式迁移识别，不决定升级通道 |
| [boot_diagnostics.c](User/boot_diagnostics.c) | 诊断模式和断电停点，开关位于对应头文件 |

C3 无缓存或失败时，保留请求并进入 IAP，不根据历史 VALID 自动返回旧 App。两个升级模块互不调用，仅共用镜像校验、Flash 和事务能力。

## 已实现能力

- 校验固件包头、目标型号、长度、包头 CRC32 和 payload CRC32。
- 跳转前检查 MSP 范围与对齐、复位入口范围及 Thumb 位。
- 从 ESP 按偏移拉取固件，支持块级 CRC16 校验与有限重试。
- INFO 握手将 `busy p...` 识别为 BUSY（传输错误码 6），先等旧 AT 命令的 `OK/ERROR`，再重新查询；整个握手总预算为 20 秒。旧命令的结束响应不能代替 INFO 成功。
- C3 使用 32 字节事务页头和 16 字节页面日志，状态由进度推导；页头、记录 CRC 与最后写入的 commit 标记用于识别中断写入。
- 先提交事务页头，再擦写 App；从 ESP 拉取时，按第 1 页至末页、最后第 0 页写入，每页回读校验后记录进度。
- C3 重启后核对缓存身份及已完成页 CRC，从下一页继续；未提交页整页重新擦写，已提交页不重复下载。
- 未完成事务只从版本、总长和 payload CRC 一致的缓存恢复；VERIFYING 阶段的完整镜像可直接完成校验提交。
- C3 返回成功后由主流程清请求并跳 App；无缓存或失败则进入 IAP。已完成事务的快速确认也必须具有可查询、完全匹配的 ESP 缓存。
- PC 本地救援采用 AA55 帧、停等 ACK/NACK、序号及整包 CRC32。
- 本地救援上一块合法重发只补 ACK，不重复写 Flash；最后一块写满后仍支持重发，序号、长度与已写内容必须一致。
- START 使用临时参数检查请求，仅在 WRITING 事务建立成功后切换 RAM 会话，拒绝请求时保留原接收进度。
- END 核对实际包头与 START 声明一致，并按 WRITING、VERIFYING、VALID 继续处理重试；VALID 收尾仍重新校验镜像。

C3 和 IAP 共用一页事务区，但按格式识别并轮流独占。IAP 保留原有顺序传输及事务格式，不提供断点续传；成功接受 START 后擦除 C3 进度并建立 IAP 事务。旧 C3 未完成事务摘要匹配时可以迁移，但没有页面日志，只能整包重来。详细接入验证见 [2026-12-03 报告](docs/test-reports/2026-12-03-progress-integration-report.md)。

### 通过串口日志验证 C3 续传

Boot 默认在 C3 阶段通过 **USART1 输出中文 UTF-8 日志**。将 STM32 **PA9/TX → USB 转串口 RX**，连接共地；仅观察日志不需要连接转串口 TX。串口助手设置 **115200、8N1、UTF-8**，关闭自动发送，建议开启日志保存。ESP 继续连接 USART2，不向 ESP 数据口输出调试文字。

1. 用 `stmota_upload.py` 向 ESP 上传高于当前 App 的版本；例如设备为 v18，就准备 v19。上传并回读通过后关闭脚本，恢复 ESP 与 STM32 的 USART2 连接，再将电脑接收线接到 PA9。
2. 打开串口助手并按升级键。页面写入、CRC 回读、进度提交及重新加载成功后才会输出 `页已提交`。
3. 在尚未出现 `VALID已提交` 时切断板子电源，再上电。电脑和串口助手保持开启，以便保存复位前后日志。
4. 对比重启后的 `已提交`、`下一页` 和 `偏移`。如果仍在写入阶段，恢复后应从下一未完成页下载；如果所有页已完成，则直接进入整包校验。

例如 41 页固件的输出可能为：

```text
[OTA] 新建事务，版本=19
[OTA] 准备下载 版本=19 已提交=0/41 下一页=1 偏移=1024
[OTA] 页已提交 页=1 进度=1/41
...
[OTA] 页已提交 页=12 进度=12/41
```

断电重启后，成功续传应看到类似：

```text
[OTA] C3升级日志
[OTA] 缓存版本=19
[OTA] 恢复事务，已提交页CRC通过 版本=19 已提交=12/41 下一页=13 偏移=13312
[OTA] 准备下载 版本=19 已提交=12/41 下一页=13 偏移=13312
[OTA] 页已提交 页=13 进度=13/41
```

Flash 提交发生在打印前，因此重启读出的已提交数量可能比断电前最后一条完整日志多一页。第 0 页最后写，看到 `已提交=40/41 下一页=0 偏移=0` 是正常的最后一页处理，不能据此判断整包重传。

出现 `已提交页CRC不匹配，整包重传` 或 `日志槽耗尽，整包重传` 才表示相应的重建原因。`VALID已提交` 表示镜像验证并提交成功，`请求已清除，准备启动App` 表示 Boot 即将跳转。进入 IAP 前日志停止，IAP ACK/NACK 数据中不追加日志；运行本地发送工具前需关闭串口助手。

错误日志区分 `传输错误` 与 `进度错误`，数值对应 `ota_transport_result_t` 和 `ota_progress_result_t`。传输错误 1/2/3/4/5/6 分别是超时、格式错误、请求不匹配、CRC 错误、参数错误、BUSY（本次请求被拒绝）。BUSY 日志后 Boot 会等待旧命令结束，再重新查询，最多等待 20 秒。

开关位于 `User/boot_ota_log.h` 的 `BOOT_OTA_LOG_ENABLE`，设为 0 可关闭日志。ARMCC 5 工程设置了 `--no_multibyte_chars`，防止本机多字节字符集误读 UTF-8 字面量；不要将 UTF-8 源码转成 GBK 后继续按 UTF-8 接收。日志发送采用有限轮询，发送异常时关闭本次日志，继续原有升级流程。

## Flash 布局

以下为 STM32 64 KiB Flash 的约定布局，地址区间均包含两端。

| 地址范围 | 用途 |
|---|---|
| `0x08000000 ~ 0x080037FF` | Boot 代码预留区，14 KiB |
| `0x08003800 ~ 0x08003BFF` | 升级事务页，1 KiB |
| `0x08003C00 ~ 0x08003FFF` | App 升级请求页，1 KiB |
| `0x08004000 ~ 0x080040FF` | 固件包头，256 字节 |
| `0x08004100 ~ 0x0800FFFF` | App 向量表与 payload |

完整包最多 `0xC000` 字节，payload 最多 `0xBF00` 字节。多字节头字段按小端存储，格式定义见 [ota_image.h](User/ota_image.h)。构建和修改分区时，应同时核对 Boot、App 链接地址与打包工具。

## 接线

| 通道 | STM32 引脚 | 连接对象 |
|---|---|---|
| USART1，本地救援 | PA9/TX、PA10/RX | PC USB 转串口，示例端口 COM4 |
| USART2，正式 ESP 通道 | PA2/TX、PA3/RX | ESP IO6/RX、IO7/TX |

串口均为 115200、8N1，设备须共地。ESP 下载口与 AT 数据口不是同一个用途；运行 `stmota_upload.py` 时，应连接 ESP 的 AT 数据口。

## 构建 Boot

1. 使用 Keil MDK 打开 `project.uvprojx`，选择 `Target 1`。
2. 当前工程配置使用 **ARMCC 5.06 update 5（build 528）**。其他机器需先配置可用工具链并重新验证。
3. 编译并确认 0 error、0 warning；检查代码布局仍在 Boot 预留区内。

下面是本机工具路径示例，在仓库根目录运行：

```powershell
& 'D:\dbh\embed_tools\keil\UV4\UV4.exe' -b .\project.uvprojx -t 'Target 1' -o .\keil_build.log
& 'D:\dbh\embed_tools\keil\ARM\ARMCC\bin\fromelf.exe' --bin --output .\Objects\bootloader.bin .\Objects\project.axf
```

Boot 二进制的烧录起点为 `0x08000000`。App payload 必须按 `0x08004100` 链接，并通过打包或升级流程提供位于 `0x08004000` 的有效包头。不要将原始 App payload 当成完整 OTA 包。

## 使用工具

需要 Python 3，操作串口需要 `pyserial`：

```powershell
python -m pip install pyserial
```

### PC 直接救援

让 STM32 进入 Boot 救援等待，关闭占用串口的终端，再运行：

```powershell
python upgrade_send.py --port COM4 --bin ..\bootloader_ac6_test\Objects\app_payload.bin
```

原始 payload 的发布版本由 `upgrade_send.py` 中的 `VERSION` 指定，使用前应根据设备当前版本设置。正常升级要求新版本更高；未完成事务的本地救援允许重新发送同版本。

### 上传到 ESP 缓存

原始 App payload 使用 `--bin`，由工具封装包头并复用 `upgrade_send.py` 的版本配置：

```powershell
python stmota_upload.py --port COM4 --bin ..\bootloader_ac6_test\Objects\app_payload.bin
```

已带 256 字节包头的完整包使用 `--package`，沿用包内版本，避免重复封装：

```powershell
python stmota_upload.py --port COM4 --package .\firmware.bin
```

上传流程包括 BEGIN、分块 WRITE、COMMIT、INFO 核对和整包回读比较。缓存准备完成后，由 App 升级按键或已接入的升级请求入口写请求页并复位，Boot 再从 ESP 拉取。

独立生成完整包可使用 `tools/package_stm32_firmware.py`，参数为 `--input`、`--output`、`--version`；版本必须按实际发布计划填写。

### 模拟 ESP 与故障注入

`tools/stmota_mock_c3.py` 提供 STMOTA INFO/READ 响应，以及 `--drop-once-offset`、`--corrupt-crc-once-offset`、`--stop-at-offset` 故障注入参数。

```powershell
python tools/stmota_mock_c3.py --help
```

模拟器输入 `--bin` 指向**完整 OTA 包**。当前正式 Boot 从 USART2 查询缓存，因此模拟器使用的 USB 转串口必须接到 USART2 通道，不能直接沿用 USART1 救援口的接线。

## 测试与证据

在仓库根目录运行：

```powershell
python -m unittest discover -s tests -v
```

- 46 项 Python 测试覆盖包格式、协议、PC 工具和事务页格式模型。
- 另外 6 项 Cortex-M3 仿真回归覆盖 27 个 C3 场景、12 个启动分流场景、19 个救援重发场景、8 个 START 会话场景和 20 个 END 场景。
- 仿真需要可选依赖 `unicorn`，并设置 `KEIL_ARMCLANG`、`KEIL_ARMLINK` 为对应工具的绝对路径；未配置时跳过这 6 项。
- 2026-12-01 验证结果：配置仿真环境后 52 项全部通过，Keil 编译 0 error、0 warning。

| 报告 | 范围 |
|---|---|
| [异常与断电测试矩阵](docs/test-reports/2026-09-18-ota-power-failure-matrix-report.md) | 12 项历史硬件测试及其覆盖限制 |
| [VALID 收尾恢复回归（历史）](docs/test-reports/2026-12-01-valid-cleanup-regression.md) | 历史实现，当前策略以模块分离报告为准 |
| [C3 与 IAP 模块分离](docs/test-reports/2026-12-01-c3-iap-separation-report.md) | 无缓存交给 IAP，独立模块及主流程分流验证 |
| [C3 v17→v18 真机验证](docs/test-reports/2026-12-01-c3-v17-to-v18-hardware-report.md) | 完整基线、用户按键、ESP 拉取升级，用户确认业务正常 |
| [救援 DATA 重发回归](docs/test-reports/2026-12-01-rescue-data-retry-regression.md) | 最后一块重发、重复块一致性及拒绝路径 |
| [START 会话回归](docs/test-reports/2026-12-01-start-session-regression.md) | 拒绝新 START 后保留原进度，事务成功后才切换会话 |
| [END 一致性与重试回归](docs/test-reports/2026-12-01-rescue-end-regression.md) | START 与实际包一致，按事务状态重试校验及收尾 |

2026-12-01，模块分离后的 C3 正常链路已完成 v17→v18 按键升级真机验证，用户确认屏幕和基本业务正常。测试在 INFO 和返回处使用过硬件断点，其余新增异常场景仍不能仅凭仿真视为真机验收通过；随机断电和长期运行需另行验证。

## 方案边界

- **单 App 槽，不支持旧版本回滚。** 进入写入后旧 App 可能已被覆盖；从匹配缓存重新下载属于恢复升级。
- 未完成事务且匹配缓存丢失时，留在 Boot 等待 PC 救援。
- 请求页只有魔数，无法区分残留请求和新人工请求；请求存在而 C3 无可用缓存时保留请求、等待 IAP，不自动返回旧 App。
- 当前校验以 CRC 为主，尚未实现固件签名验证；同版本/低版本限制不等同于安全防回滚机制。
- 本仓库提供 ESP 缓存到 STM32 的升级链路；云端触发、HTTPS 下载和平台侧验收需结合 App 与 ESP 工程确认，不能仅依据本仓库认定云端整链路已完成。

更多设计及实施记录见 [docs/superpowers](docs/superpowers)。
