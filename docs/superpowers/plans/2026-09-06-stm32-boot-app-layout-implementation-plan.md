# STM32 Boot/App 地址打通与固件包基线实施计划

> 对应设计：`docs/superpowers/specs/2026-09-06-esp32c3-cloud-ota-single-app-design.md`

## 本计划范围

本计划只完成整个云端 OTA 的第一个可验证里程碑：让当前无下载区 Bootloader 与 AC6 App 使用最终内存布局，并生成格式明确的 STM32 固件包。完成后仍使用 PC 串口工具做一次 Boot 到 App 的验证，不安装或修改 ESP-AT。

这样可以先独立证明以下事实：

- Boot 代码不会覆盖两个状态页。
- App 确实链接并运行在 `0x08004100`。
- 固件头确实位于 `0x08004000`。
- Boot 跳转后 SysTick、USART2 和现有外设中断正常。
- 当前约 40 KB App 能装入最终可用空间。

后续“单 App 掉电安全协议”和“自定义 ESP-AT”分别编写下一份实施计划，不能与本里程碑混在一次修改中。

## 工程与约束

- Boot 工程：`D:\jieli_project\boot`，Target 为 `Target 1`，当前 ARMCC5。
- App 工程：`D:\jieli_project\bootloader_ac6_test`，只修改 `Target_AC6`，编译器 ArmClang 6.23、O1。
- Keil：`D:\dbh\embed_tools\keil\UV4\UV4.exe`。
- AC6 fromelf：`D:\dbh\embed_tools\keil\ARM\ARMCLANG\bin\fromelf.exe`。
- Boot 仓库当前已有用户修改 `project.uvprojx`；实施时必须在现有内容上做最小修改，不得恢复或覆盖。
- App 仓库存在多项用户业务修改；除计划点名文件外不得编辑、格式化或清理。
- 任何输出不得回显 App 中的网络账号、密码、Token、服务器或 API 密钥。

## 任务 1：建立可复现的构建基线

### 涉及文件

- 只读：`D:\jieli_project\boot\project.uvprojx`
- 只读：`D:\jieli_project\boot\Objects\project.build_log.htm`
- 只读：`D:\jieli_project\boot\Listings\project.map`
- 只读：`D:\jieli_project\bootloader_ac6_test\project.uvprojx`
- 只读：`D:\jieli_project\bootloader_ac6_test\Objects\project.build_log.htm`
- 只读：`D:\jieli_project\bootloader_ac6_test\Listings\project.map`

### 步骤

1. 分别执行 `git status --short` 和 `git diff --stat`，记录两个仓库的用户修改，确认没有计划外文件将被覆盖。
2. 使用 Keil 命令行完整构建 Boot：

   ```powershell
   & 'D:\dbh\embed_tools\keil\UV4\UV4.exe' -r 'D:\jieli_project\boot\project.uvprojx' -t 'Target 1' -o 'D:\jieli_project\boot\Objects\baseline-rebuild.log'
   ```

3. 使用 Keil 命令行完整构建 App 的 `Target_AC6`：

   ```powershell
   & 'D:\dbh\embed_tools\keil\UV4\UV4.exe' -r 'D:\jieli_project\bootloader_ac6_test\project.uvprojx' -t 'Target_AC6' -o 'D:\jieli_project\bootloader_ac6_test\Objects\baseline-rebuild.log'
   ```

4. 检查两份构建日志的编译器、Program Size、0 error/0 warning；若出现 `CreateProcess failed`，该次构建无效，先修复工具链调用再继续。
5. 检查 map 时间戳确实属于本次构建。记录：
   - Boot 的 Load/Execution Region 基址、最大范围、Total ROM Size。
   - App 的 Load/Execution Region 基址、最大范围、Total ROM Size。
6. 不提交构建产物；若日志或产物被 Git 跟踪，仅报告状态，不擅自删除。

### 通过条件

- Boot 与 App 都产生一次可信的完整构建。
- 已确认当前 App 尚位于 `0x08000000`，后续变更有可比较基线。
- 已确认当前 App ROM 小于最终可用的 `0xBF00` 字节；若不满足，停止地址迁移并先做容量评审。

## 任务 2：建立固件格式的单一协议定义

### 新增文件

- `D:\jieli_project\boot\User\ota_image.h`
- `D:\jieli_project\boot\tools\package_stm32_firmware.py`
- `D:\jieli_project\boot\tests\test_package_stm32_firmware.py`

### 修改文件

- `D:\jieli_project\boot\User\flash.h`

### 步骤

1. 在 `ota_image.h` 定义固定宽度、无隐式填充依赖的字段偏移和常量：
   - 固件头大小 `0x100`。
   - `FW_MAGIC`。
   - header version 1。
   - target 字符串 `stm32f103c8-dashboard-v1` 及其确定性 CRC32 target ID。
   - payload 长度、payload CRC32、header CRC32 的偏移。
   - CRC-32/ISO-HDLC 参数。
2. 不直接把一个 C 结构体强制转换到 Flash；Boot 使用显式小端读取函数解析字段，避免 ARMCC5/AC6 的结构体填充差异。
3. `flash.h` 只保留地址布局和 Flash 操作接口，固件格式常量改为包含 `ota_image.h`，消除 `FW_MAGIC`、头大小的重复定义。
4. `package_stm32_firmware.py` 接收以下命令行参数：

   ```text
   --input <AC6 payload bin>
   --output <完整固件包>
   --version <uint32>
   ```

5. 打包脚本执行：
   - 拒绝空 payload。
   - 拒绝 `0x100 + payload_size > 0xC000`。
   - 对 payload 计算 CRC-32/ISO-HDLC。
   - 生成 256 字节、未使用区域为 `0xFF` 的头。
   - 对头偏移 `0–251` 计算 header CRC32，并写入最后 4 字节。
   - 输出完整包和不含敏感数据的摘要信息。
6. 单元测试至少覆盖：
   - 正常短 payload 的字段、长度和两个 CRC。
   - 空输入被拒绝。
   - 超过 `0xBF00` 的 payload 被拒绝。
   - 改动一个 payload 字节后 CRC 不匹配。
   - 改动一个 header 字节后 header CRC 不匹配。
7. 执行：

   ```powershell
   python -m unittest discover -s 'D:\jieli_project\boot\tests' -p 'test_package_stm32_firmware.py'
   ```

### 通过条件

- Python 单元测试全部通过。
- Boot 中不再出现第二份相互独立的固件格式常量。
- 打包脚本生成的头可以由测试代码逐字段解析。

### 建议提交

```text
feat: define STM32 OTA image format and packer
```

## 任务 3：为 Boot 预留事务页并强化跳转校验

### 修改文件

- `D:\jieli_project\boot\project.uvprojx`
- `D:\jieli_project\boot\User\flash.h`
- `D:\jieli_project\boot\User\main.c`

### 步骤

1. 在 `flash.h` 明确：

   ```text
   BOOT_END              = 0x08003800
   OTA_TRANSACTION_ADDR  = 0x08003800
   OTA_REQUEST_ADDR      = 0x08003C00
   APP_HEADER_ADDR       = 0x08004000
   APP_VECTOR_ADDR       = 0x08004100
   APP_END               = 0x08010000
   ```

2. 在 Boot 的 `Target 1` 中把 IROM1 从 `0x08000000/0x4000` 收紧为 `0x08000000/0x3800`。只修改 Target 所需 XML 节点，不重写整个工程文件，保留用户现有差异和换行风格。
3. `jump_to_app()` 在关闭中断和设置 MSP 前依次校验：
   - 固件头 magic、header version、header size、header CRC。
   - target ID。
   - payload size 大于向量表最小长度，且不超过 `APP_END-APP_VECTOR_ADDR`。
   - payload CRC 是否在本阶段每次启动计算：本里程碑先计算，以验证格式闭环；后续可根据启动时间实测决定优化。
   - MSP 位于 `0x20000000–0x20005000` 且满足 8 字节对齐。
   - Reset_Handler 最低位为 1，清除 Thumb 位后的地址位于 payload 范围。
4. 跳转前执行最小必要清理：
   - 禁止全局中断。
   - 停止 SysTick 并清零其当前值。
   - 禁用 Boot 使用的 USART 接收中断。
   - 清除 NVIC 已启用和挂起位。
   - 设置 MSP 后立即调用 Reset_Handler，不再访问 Boot 的栈或全局变量。
5. 不在本任务实现 WRITING/VERIFYING 状态机，也不改变现有串口升级数据流；这些属于下一里程碑。
6. 完整构建 Boot，检查：
   - 0 error、0 warning。
   - map 的 `ER_IROM1` 最大值为 `0x3800`。
   - Total ROM Size 小于 14 KB，并保留增长余量。

### 通过条件

- Boot map 明确证明代码不会进入 `0x08003800` 及之后区域。
- 人为破坏 magic、header CRC、MSP 或 Reset_Handler 时，Boot 均拒绝跳转。

### 建议提交

```text
feat: reserve OTA metadata pages and validate app image
```

## 任务 4：将 AC6 App 重定位到最终向量地址

### 修改文件

- `D:\jieli_project\bootloader_ac6_test\project.uvprojx`
- `D:\jieli_project\bootloader_ac6_test\Start\system_stm32f10x.c`

### 步骤

1. 只修改 `Target_AC6` 的 IROM1：

   ```text
   Start = 0x08004100
   Size  = 0x0000BF00
   ```

   不修改旧 `Target 1`，避免把 ARMCC5 历史 Target 与当前 AC6 基线混在一起。
2. 将 `VECT_TAB_OFFSET` 从 `0x0` 改为 `0x4100`，保留 `SCB->VTOR = FLASH_BASE | VECT_TAB_OFFSET` 逻辑。
3. 添加编译期检查或清晰注释，说明向量地址必须与 Boot 的 `APP_VECTOR_ADDR` 一致，且 `0x08004100` 满足当前 Cortex-M3 向量表对齐要求。
4. 完整构建 `Target_AC6`。
5. 检查 build log：ArmClang 6.23、O1、0 error、0 warning、无 `CreateProcess failed`。
6. 按 map-first 证据核对：
   - Load Region 和 Execution Region 基址均为 `0x08004100`。
   - image entry point 落在 App 区。
   - 向量表符号位于 `0x08004100`。
   - ROM 结束地址不超过 `0x08010000`。
7. 该仓库已有用户修改。提交时只暂存本任务的两个文件，不得把 OLED、USART、调度器或 ESP 状态机等用户修改带入提交。

### 通过条件

- map 证明 App 没有任何加载段位于 Boot 或状态页。
- App ROM 总量小于 `0xBF00`，并报告剩余字节数。

### 建议提交

```text
build: relocate AC6 app behind bootloader header
```

## 任务 5：生成最终格式固件包并适配本地发送工具

### 修改文件

- `D:\jieli_project\boot\upgrade_send.py`

### 步骤

1. 使用 AC6 fromelf 从已重定位的 AXF 生成纯 payload：

   ```powershell
   & 'D:\dbh\embed_tools\keil\ARM\ARMCLANG\bin\fromelf.exe' --bin --output 'D:\jieli_project\bootloader_ac6_test\Objects\app_payload.bin' 'D:\jieli_project\bootloader_ac6_test\Objects\project.axf'
   ```

2. 调用打包脚本生成完整固件包，例如：

   ```powershell
   python 'D:\jieli_project\boot\tools\package_stm32_firmware.py' --input 'D:\jieli_project\bootloader_ac6_test\Objects\app_payload.bin' --output 'D:\jieli_project\boot\Objects\stm32_app_v3.bin' --version 3
   ```

3. 修改 `upgrade_send.py`：
   - 改为读取已经打包完成的固件，不再自行拼接旧的 8 字节头。
   - 从新固件头读取并显示版本、长度和 target ID。
   - 发送前验证 header CRC 和 payload CRC。
   - START 中的版本来自固件头，避免脚本配置与镜像版本不一致。
   - 本里程碑暂时保留现有 PC 主动推送协议和传输整包 CRC，以便验证当前 Boot；不得把它误写成最终 ESP 请求响应协议。
4. 为发送工具的纯解析逻辑增加不连接串口的单元测试，至少覆盖错误 magic、错误 CRC、截断文件和超大文件。
5. 运行所有 Python 测试，然后完整构建两端。

### 通过条件

- `stm32_app_v3.bin` 的第 0 字节对应 `0x08004000`，第 `0x100` 字节对应 `0x08004100`。
- 固件包大小恰好等于 `0x100 + payload_size`。
- 发送工具不再维护独立 VERSION 或旧头格式。

### 建议提交

```text
feat: send validated packaged app images
```

## 任务 6：真机 Boot 到 App 冒烟验证

### 前置检查

1. 确认 Boot 使用的升级串口当前接线仍为 USART1（PA9/PA10）；本里程碑先验证旧发送链路，不在同一次测试中切换到 C3 的 USART2。
2. 保存 ESP32-C3 当前 AT 固件，不刷写 C3。
3. 使用 ST-Link 确认 Bootloader 已烧入 `0x08000000`，且写保护/读保护状态符合开发环境预期。

### 测试步骤

1. 使用更新后的 `upgrade_send.py` 发送完整固件包。
2. 记录 Boot 的 ACK/NACK、CRC 结果和最终跳转结果。
3. App 启动后验证：
   - 系统 LED/显示启动正常。
   - SysTick 递增。
   - USART2 能与当前 ESP-AT 通信。
   - MQTT、时间和天气至少完成一次正常业务流程。
   - 按键、OLED、ST7789、DHT11 中断或调度行为没有因 VTOR 错误而失效。
4. 复位至少 10 次，确认每次都由 Boot 稳定跳转 App。
5. 分别制作 magic、header CRC、MSP 和 Reset_Handler 被破坏的测试包，确认 Boot 留在恢复模式，不发生 HardFault 或随机跳转。
6. 本里程碑不做写入中断电测试；当前直接从第一页写入仍不满足断电安全。必须在结果记录中明确这一边界。

### 通过条件

- 正确固件稳定启动，错误固件稳定拒绝。
- 真机证明向量表重定位后所有已用中断正常。
- 构建证据、串口日志和真机现象一致。

## 任务 7：里程碑收尾

### 步骤

1. 更新 `D:\jieli_project\boot\AI交接记忆.md` 或在不存在时新建阶段记录，区分：
   - 已实现并编译通过。
   - 用户真机实测通过。
   - 下一阶段才实现的掉电安全与 ESP-AT 缓存。
2. 再次运行：

   ```powershell
   git -C 'D:\jieli_project\boot' status --short
   git -C 'D:\jieli_project\bootloader_ac6_test' status --short
   ```

3. 确认没有提交构建产物、真实凭据或用户无关修改。
4. 下一份计划以本里程碑的真机结果为输入，覆盖：
   - Boot 切换到 USART2。
   - offset 请求响应协议。
   - WRITING/VERIFYING 状态页。
   - 第一页最后写。
   - 系统化断电矩阵。

## 计划完成判据

只有以下条件全部成立，才进入自定义 ESP-AT 阶段：

1. Boot map 上限为 `0x08003800`。
2. App map 基址为 `0x08004100`，末地址小于等于 `0x08010000`。
3. 固件头、payload 和 CRC 覆盖范围由自动测试闭环验证。
4. 正确包能通过 Boot 启动，四类故意损坏包均被拒绝。
5. App 的现有外设与 ESP-AT 业务经真机验证未因重定位回归。
6. 用户工作区原有修改得到保留，提交范围清晰可审计。
