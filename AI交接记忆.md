# STM32 + ESP32-C3 云端 OTA 交接记录

更新时间：2026-09-07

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
