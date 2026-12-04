# STM32 + ESP32-C3 云端 OTA 交接记录

更新时间：2026-09-11（章节按时间顺序追加，越靠后越新；顶部"已经完成"一节写于 2026-09-07，最新状态见文末）

## 已经完成并由工具验证的内容

- Boot 固定链接在 `0x08000000 ~ 0x080037FF`，状态页从 `0x08003800` 开始。
- App 固件头位于 `0x08004000`，App 向量表位于 `0x08004100`。
- 当前固件包版本为 3，总长 40824 字节；payload 为 40568 字节。
- Python 打包与发送工具共有 10 个单元测试，全部通过。
- Boot 和 App 都已完整重编译，均为 0 error、0 warning。
- PC 通过 USART1/COM4 发送固件：START、160 个 DATA 块、END 全部收到 ACK。
- Boot 对完整包 CRC32 校验成功，随后跳转 App。
- J-Link 运行现场证明：
  - PC=`0x08007964`，由 App map 映射到 `scheduler_run()`。
  - VTOR=`0x08004100`。
  - CFSR/HFSR 均为 0，没有 Cortex-M 异常。
  - Flash 中固件头、payload 长度、CRC、MSP、Reset_Handler 与打包输出一致。

## 本次发现的重要下载陷阱

不要直接在 J-Link Commander 中执行：

```text
loadfile project.axf
```

本机组合下，该命令只烧入了代码段，没有把 ARMCC scatter-loading 所需的
`.data` 初始值装入 Flash。复位后 `update_usart` 被复制成全 `0xFFFFFFFF`，
第一次调用 `GPIO_Init()` 就产生 IMPRECISERR/HardFault。

已经验证可用的方式是先生成完整 Flash 装载镜像：

```powershell
& 'D:\dbh\embed_tools\keil\ARM\ARMCC\bin\fromelf.exe' `
  --bin `
  --output 'D:\jieli_project\boot\Objects\bootloader.bin' `
  'D:\jieli_project\boot\Objects\project.axf'
```

然后使用：

```text
loadbin D:\jieli_project\boot\Objects\bootloader.bin, 0x08000000
```

生成的 bin 为 4196 字节，尾部包含 USART1、GPIOA、PA9/PA10、115200 等
`.data` 初始值。写入后 Boot 正常停在 `main()` 等待循环，USART1 BRR=`0x271`、
CR1=`0x202C`。

## 仍需用户观察确认的项目

工具已经证明 App 调度器正常运行，但屏幕、按键、天气、时间和 MQTT 的实际业务
现象仍需要人在板子旁观察。未得到用户明确反馈前，不能把这些项目写成“真机通过”。

## 下一阶段

先执行 `docs/superpowers/plans/2026-09-07-single-app-power-safe-ota-plan.md`：

- Python 模拟 ESP32-C3 的 STMOTA 命令。
- Boot 主动按 offset 拉取固件。
- WRITING/VERIFYING/VALID 事务记录。
- 固件第一页最后写。
- 完成重试、错误包和断电恢复矩阵后，再安装并定制 ESP-AT。

## 工作区保护

- `D:\jieli_project\bootloader_ac6_test` 中 OLED、USART、调度器、ESP 等业务文件
  存在用户自己的未提交修改，后续不得顺手格式化、恢复或混入无关提交。
- 不得把 Wi-Fi 密码、MQTT 密钥、Token、服务器私钥写入源码、示例、日志或提交。

## 2026-09-09 真机补充

- 用户已验证升级过程中断电后，设备能够重新进入 Boot 并等待 PC 本地救援升级。
- 该结果证明当前测试断电点的未完成事务恢复入口有效，但仍不能代替全部 WRITING/VERIFYING 断电点矩阵。

## ESP32-C3 硬件基线（2026-09-10）

- 用户使用合宙 `CORE-ESP32-C3` 经典版开发板，带 Type-C、板载 USB 转串口、BOOT 和 RST 按键，默认外置 4MB Flash。
- C3 当前运行乐鑫官方 ESP-AT 固件，不是用户自编译固件。2026-09-10 `AT+GMR` 已确认：AT `v4.1.1.0`（ESP32-C3，源码标识 `ba4dd0e`），SDK `v5.4.1-643-g8ad0d3d8f2-dirty`，Bin `v4.1.1.0(MINI-1)`，编译时间 2025-08-01。定制应优先从 ESP-AT `v4.1.1.0` 发布分支开始。
- 资料：`https://wiki.luatos.com/chips/esp32c3/index.html`。
- 操作视频：`https://www.bilibili.com/opus/1014689047381016585`。
- 板卡资料标明 UART0 为 GPIO21(TX)/GPIO20(RX)且承担下载，UART1 可使用 GPIO0(TX)/GPIO1(RX)。当前 PCB 与 STM32 的实际连线仍需查原理图/测量确认，不能凭照片决定最终 STMOTA 串口。

## ESP-AT 本地源码与基线编译（2026-09-10）

- ESP-AT 工程固定放在 `D:\jieli_project\esp-at-c3-stmota`，精确检出标签 `v4.1.1.0`，提交 `7c092f9aee793d6dbfae31e7585637baa14fb4ce`；该提交与板上 `AT+GMR` 的编译标识 `7c092f9a` 一致。
- 配套 ESP-IDF 为 `v5.4.1-643-g8ad0d3d8f2`，提交 `8ad0d3d8f2faab752635bee36070313c47c07a13`，也与板上 `AT+GMR` 一致。
- 已创建本地开发分支 `stmota-v4.1.1.0`。模块配置为 `ESP32C3 / MINI-1 / 4MB / Wi-Fi + BLE / OTA / TX GPIO7 / RX GPIO6 / 非静默`。
- Windows 下应使用 `C:\Users\dbh\.espressif\python_env\idf5.4_py3.12_env\Scripts\python.exe build.py build`；ESP-AT 的 `requirements.txt` 已安装进该虚拟环境。
- 零源码修改的官方基线已成功完成 1317 个目标的全量编译。`build\factory\factory_MINI-1.bin` 为 4,194,304 bytes，SHA256=`342ED0497A62B6A527945C9F591854CEEC23E4C18C24D955211FFF7B760A9102`；`build\esp-at.bin` 为 1,797,920 bytes。
- 基线构建完成时尚未烧入 C3；随后已按下一条记录完成首次烧写。
- 2026-09-10 已确认 Type-C 下载口为 `COM6`，芯片为 ESP32-C3 revision v0.4；已将上述 4MB 官方基线完整写入地址 `0x0`，esptool 写后哈希校验通过并自动复位。Type-C 下载口在应用启动后没有返回 `AT+GMR`；MINI-1 的 AT 数据口仍是 GPIO7(TX)/GPIO6(RX)，验证 AT 时需接回独立串口线，STM32 暂不连接。
- 用户随后通过独立 AT 串口真机验证成功：`AT` 返回 `OK`；`AT+GMR` 返回 AT `v4.1.1.0(ba4dd0e)`、SDK `v5.4.1-643-g8ad0d3d8f2-dirty`、Bin `v4.1.1.0(MINI-1)`，新编译时间为 `2026-09-10 11:08:34`。这证明刚生成并烧入的本地官方基线能够正常启动和响应 AT。两条命令前仍出现 `busy p...`，但随后完整返回并以 `OK` 结束。
- ESP-AT 分支提交 `6610775` 新增独立 `components/stmota` 组件和 `AT+STMOTAINFO?`。当前无缓存固件时输出 `+STMOTAINFO:0`，再由 ESP-AT 框架输出 `OK`；test/setup/execute 形式未注册回调，应返回 `ERROR`。增量构建成功，map 已确认注册函数和查询回调进入最终 ELF，`esp-at.bin` 为 1,798,080 bytes。
- 上述 STMOTA INFO 固件已通过 COM6 完整写入 4MB Flash，esptool 写后哈希校验通过并自动复位。尚待用户通过独立 AT 串口验证正常查询与错误命令形式；本阶段 STM32 不连接。
- 2026-09-10 21:04 用户完成 STMOTA INFO 真机验收：`AT` 与 `AT+GMR` 正常；`AT+STMOTAINFO?` 返回 `+STMOTAINFO:0` 后 `OK`；`AT+STMOTAINFO`、`AT+STMOTAINFO=1`、`AT+STMOTAINFO=?` 均返回 `ERROR`。第一阶段全部通过。该镜像的 GMR 编译标识为 `0752881`，因为构建发生在实现提交 `6610775` 之前；源码已参与构建，不代表实现缺失，下一次构建会刷新标识。

## ESP32-C3 缓存上传第二阶段实机结果（2026-09-10）

- ESP 自定义分区已改为 52KB `stmota`（`0x47000~0x53FFF`）和 48KB FATFS（`0x54000~0x5FFFF`）；生成表已反解析核对。
- ESP-AT 新增 BEGIN、WRITE、COMMIT、READ，源码提交 `db125b2`。完整 4MB 镜像已烧入 COM6，写后 Hash 校验通过。
- PC 工具 `stmota_upload.py` 默认走 COM4，固件路径和版本继续复用 `upgrade_send.py` 的 `BIN_PATH` 与 `VERSION`，不需要每次手工指定 bin。
- 当前实测版本 10：payload 41,272 字节，完整包 41,528 字节，payload CRC32=`0x511144CC`。PC→ESP 的 BEGIN、分块 WRITE、COMMIT、INFO 校验、全包 READ 回读逐字节比较全部通过。
- PC 协议与上传相关 Python 测试共 44 项全部通过。PowerShell 中中文进度文字可能因控制台代码页显示成乱码，只是显示问题，不影响串口字节和测试结果。
- 尚未完成的是 ESP→STM32 Boot 真机链路。下一步连接 C3 AT UART 与 STM32 OTA UART并共地，然后按 App OTA 短按键，让 App 写请求标志并软件复位，由 Boot 执行 INFO/READ 拉取版本 10。
- **上述"下一步"已于 2026-09-11 完成，见下一节"ESP→STM32 Boot 完整链路真机通过"。本行保留为当时（09-10）的阶段记录，不代表当前状态。**

## ESP→STM32 Boot 完整链路真机通过（2026-09-11）

- 原理图确认板载实际连接为 STM32 USART2：`PA2/TX -> ESP IO6/RX`，`PA3/RX <- ESP IO7/TX`；USART1 PA9/PA10 只留给 COM4 本地救援。之前沿用 PC 模拟配置 USART1 会读到浮空乱码。
- Boot 的 `c3_transport_usart` 已切为 USART2/PA2/PA3/115200，并有限跳过 ESP-AT 的命令回显、空行、`busy p...`；STMOTA 业务格式及 CRC 校验保持严格。
- 缓存版本提升至 11后完成真机升级：总包 41,528 字节，payload CRC32=`0x511144CC`；事务状态完整经历 WRITING、VERIFYING、VALID，请求页清空，App 包头版本为 11。
- J-Link 现场确认 VTOR=`0x08004100`、PC=`0x08009DFA`，已进入 App。临时诊断变量随后移除；最终 Boot Code=8342、RO-data=278、RW-data=100、ZI-data=2660，0 error、0 warning，并已烧录 Verify 成功。

## 版本 12 最终验收与后续方向（2026-09-17）

- 用户已确认版本 12 升级后屏幕和 App 业务正常，PC→ESP→STM32 的完整本地 OTA 链路正式验收完成。
- USART1/PA10 在CH340断电时捕获的 `41 00 00...` 是浮空、钳位或串扰导致的伪数据，不是ESP响应。正式ESP链路固定为USART2：PA2/TX→IO6/RX，PA3/RX←IO7/TX。
- 版本11升级后曾卡在App的 `watch_dog_init()`；现场为IPSR=0、CFSR/HFSR=0、IWDG SR=0x03，PC停在PVU/RVU同步等待循环。根因是Boot直接跳转后LSI不一定启动，而旧代码无限等待IWDG同步。
- 版本12修复为先启用并等待LSI，再配置IWDG；LSI和同步等待都有上限，避免永久卡死，并在启动看门狗前重装计数器。
- 版本12 payload 41,400字节，完整包41,656字节，payload CRC32=`0x098AE135`。ESP上传、COMMIT、INFO、全包读回通过；STM32事务完整经历WRITING、VERIFYING、VALID。
- 最终现场：App包头版本12，VTOR=`0x08004100`，PC位于`scheduler_run()`，无Cortex-M异常，请求页为`0xFFFFFFFF`，OTA按键处于释放状态。用户确认实际显示正常。
- 下一阶段不再修改Boot主体，重点转向真正云端下发：生成可托管的完整固件包，在ESP增加HTTPS下载到stmota缓存的入口，App收到OneNET命令后等待ESP下载和INFO确认，再写请求并复位。
- 云端开发前补齐断电/异常矩阵：ESP下载中断电、WRITING/VERIFYING断电、无缓存、串口断线、同版本、低版本和连续升级。
