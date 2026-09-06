# ESP32-C3 云端缓存与 STM32 单 App 区 OTA 设计

## 1. 背景与目标

STM32 项目已经具备串口 Bootloader，并已从“App 区 + 内部下载区”改回“仅一个 App 区、Boot 直接写 App”的版本。当前应用固件 ROM 约 40 KB，而 STM32 总 Flash 为 64 KB，无法继续在内部同时保留完整下载区和 App 区。

现有联网应用使用 ESP32-C3 的 ESP-AT 固件完成 Wi-Fi、MQTT、天气和时间业务。直接把 ESP32-C3 改成普通 ESP-IDF 应用会导致这些 AT 功能失效，并迫使 STM32 同时迁移全部网络业务，范围过大。

本设计的目标是：

1. 沿用 `D:\jieli_project\boot` 中当前无下载区 Bootloader。
2. 基于官方 ESP-AT 源码编译 ESP32-C3 自定义固件，保留现有 AT 命令。
3. 在 ESP32-C3 的外置 4 MB Flash 中增加 STM32 固件缓存分区。
4. ESP32-C3 先从云端下载并验证完整 STM32 固件，再由 STM32 Bootloader 通过 UART 分块读取。
5. STM32 只有一个 App 区时，升级中断后旧 App 不保证保留，但 Bootloader 必须始终可恢复，不能跳转残缺 App。

## 2. 非目标

第一版不实现以下内容：

- STM32 内部 A/B 双镜像或旧版本回滚。
- STM32 页级断点续传；中断后从头重新烧写。
- 通过 MQTT 承载整个二进制固件。
- ESP32-C3 自身的 OTA 升级。
- 固件数字签名；第一版先完成 HTTPS、SHA-256、CRC32 和目标型号校验。
- 重构 STM32 当前 Wi-Fi、MQTT、天气、时间等已有业务。

## 3. 总体架构

数据路径如下：

```text
云端 manifest + STM32 固件
              |
              | HTTPS
              v
ESP32-C3 自定义 ESP-AT 固件
  - 保留现有 ESP-AT 命令
  - 下载到 stm32_fw 分区
  - 校验长度和 SHA-256
              |
              | UART / 自定义 AT 命令
              v
STM32 App
  - 查询或接收固件就绪状态
  - 写入升级请求并复位
              |
              v
STM32 Bootloader
  - 向 C3 查询固件信息
  - 分块读取并直接写唯一 App 区
  - 回读并校验 CRC32
  - 成功提交后跳转新 App
```

网络下载与 STM32 Flash 编程分成两个独立事务。只有 ESP32-C3 已经保存并验证完整固件后，STM32 才允许进入破坏旧 App 的写入阶段。

## 4. 工程边界

- STM32 Bootloader：继续位于 `D:\jieli_project\boot`。
- STM32 App：继续位于 `D:\jieli_project\bootloader_ac6_test`，后续只进行链接地址、向量表、固件头和升级触发所需修改。
- ESP-AT 自定义组件：后续放在 `D:\jieli_project\boot\esp32c3_stm32_ota`，与 Bootloader 协议共同版本管理，但不加入 Keil Target。
- 协议常量在设计上只有一个定义来源；ESP 与 STM32 可各自生成或维护语言适配头文件，协议版本必须显式校验。

任何源码、日志、manifest 示例和提交记录都不得包含真实 Wi-Fi 密码、MQTT 密钥、Token、服务器密钥或 API 密钥。

## 5. STM32 Flash 布局

STM32 Flash 固定为 64 KB：

| 地址范围 | 大小 | 用途 |
|---|---:|---|
| `0x08000000–0x080037FF` | 14 KB | Bootloader 代码与只读数据 |
| `0x08003800–0x08003BFF` | 1 KB | Boot 管理的升级事务记录 |
| `0x08003C00–0x08003FFF` | 1 KB | App 写入的 OTA 请求记录 |
| `0x08004000–0x080040FF` | 256 B | STM32 固件头 |
| `0x08004100–0x0800FFFF` | 约 47.75 KB | App 向量表、代码和只读数据 |

Bootloader 的链接上限必须收紧到 `0x08003800`，避免代码增长后覆盖两个状态页。App 必须链接到 `0x08004100`，并将 `SCB->VTOR` 设置为同一地址。Boot 跳转时从 `0x08004100` 读取 MSP，从 `0x08004104` 读取 Reset_Handler。

当前 Boot 已使用 `APP_ADDR=0x08004000` 和 `FW_HEADER_SIZE=0x100`，可以沿用；但其直接从 `APP_ADDR` 开始写入的顺序必须修改，否则升级刚开始就会让旧 App 看起来像一个可能有效的新镜像。

## 6. ESP32-C3 Flash 分区

目标板为 AirM2M/合宙 CORE ESP32-C3，资料标称默认外置 4 MB SPI Flash。实施前仍使用 `esptool flash-id` 读取实际容量，不以照片代替探测结果。

自定义 ESP-AT 固件在用户分区表中增加：

| 分区名 | 建议大小 | 用途 |
|---|---:|---|
| `stm32_fw` | 256 KB | 保存完整 STM32 固件包 |
| `stm32_meta` | 4 KB | 保存下载状态、版本、长度、摘要和记录校验 |

256 KB 明显大于当前 48 KB 的 STM32 App 上限，并为以后更换更大容量 STM32 留出余量。分区的最终偏移由所选 ESP-AT 模组配置和现有分区表决定，不能在未生成并检查分区表前硬编码。

写入规则：

1. 先把 `stm32_meta` 标为下载中。
2. 擦除 `stm32_fw` 所需范围。
3. HTTPS 数据流分块写入 `stm32_fw`。
4. 下载结束后从分区回读并计算 SHA-256。
5. 长度、SHA-256 和 manifest 均匹配后，最后提交“固件就绪”记录。
6. 任何失败都不得留下可被查询为 READY 的记录。

## 7. 云端文件格式

云端发布两个对象：

```text
manifest.json
stm32_app_<version>.bin
```

manifest 的逻辑字段为：

| 字段 | 类型 | 含义 |
|---|---|---|
| `schema` | 整数 | manifest 格式版本，第一版为 1 |
| `target` | 字符串 | 固定为 `stm32f103c8-dashboard-v1`，防止刷错项目 |
| `version` | 无符号 32 位整数 | 单调递增的 STM32 固件版本 |
| `size` | 无符号整数 | 完整固件包字节数，必须不大于 STM32 App 区 |
| `url` | HTTPS URL | 固件下载地址 |
| `crc32` | 8 位十六进制字符串 | App 有效载荷 CRC32，必须等于固件头的 `payload_crc32` |
| `sha256` | 64 位十六进制字符串 | ESP32-C3 下载缓存校验值 |

MQTT 仅用于发布“有新版本”和 manifest 地址，不承载固件二进制。ESP32-C3 使用 HTTPS 下载 manifest 和固件，并验证服务器证书，不允许为了调试长期关闭证书校验。

## 8. STM32 固件头

固件包从 `0x08004000` 对应字节开始，前 256 字节为固件头，随后是链接地址为 `0x08004100` 的 App 镜像。

固件头至少包含：

| 字段 | 建议类型 | 含义 |
|---|---|---|
| `magic` | `uint32_t` | 现有 `FW_MAGIC` |
| `header_version` | `uint16_t` | 固件头格式版本 |
| `header_size` | `uint16_t` | 固定为 256 |
| `target_id` | `uint32_t` | 对 UTF-8 字符串 `stm32f103c8-dashboard-v1` 计算下述 CRC32 所得的固定目标标识 |
| `firmware_version` | `uint32_t` | 固件版本 |
| `payload_size` | `uint32_t` | 256 字节头之后的有效载荷长度 |
| `payload_crc32` | `uint32_t` | 对 App 有效载荷计算的 CRC32 |
| `header_crc32` | `uint32_t` | 放在 256 字节头的最后 4 字节，对头部偏移 `0–251` 计算 |

其余字节填充为 `0xFF`。`payload_crc32` 只覆盖头部之后的 `payload_size` 字节；`header_crc32` 只覆盖头部偏移 `0–251`，因此不存在 CRC 字段包含自身的循环定义。两者均使用当前 Boot 已采用的 CRC-32/ISO-HDLC 参数：反射多项式 `0xEDB88320`、初值 `0xFFFFFFFF`、最终异或 `0xFFFFFFFF`。

## 9. 自定义 ESP-AT 命令

自定义命令使用 `STMOTA` 前缀，避免与官方命令冲突。第一版命令固定如下：

| 语义 | STM32 App/Boot 请求 | 返回内容 |
|---|---|---|
| 启动下载 | `AT+STMOTASTART="<manifest_url>"` | 已受理或明确错误码 |
| 查询状态 | `AT+STMOTASTATE?` | IDLE、DOWNLOADING、READY、FAILED 及版本信息 |
| 查询固件信息 | `AT+STMOTAINFO?` | 协议版本、target、版本、长度、CRC32、建议块大小 |
| 读取固件块 | `AT+STMOTAREAD=<request_id>,<offset>,<length>` | request_id、offset、实际长度、二进制数据、CRC16 |
| 上报升级结果 | `AT+STMOTARESULT=<version>,<result>` | 已记录 |
| 清除缓存 | `AT+STMOTACLEAR` | 仅在升级成功或显式维护操作后清除 |

固件数据不可作为普通可变长度文本直接打印。`STMOTAREAD` 响应先输出固定文本头 `+STMOTADATA:<request_id>,<offset>,<length>,<crc16>\r\n`，随后严格输出 `<length>` 个原始字节，最后输出 `\r\nOK\r\n`。STM32 收到文本头后按长度读取二进制区，不能在二进制区搜索 `\r\n`、零字节或 `OK`。

## 10. UART 与协议规则

现有 App 的 ESP 通道为 USART2（PA2/PA3），而当前 Bootloader 升级口是 USART1（PA9/PA10）。最终 Bootloader 必须使用 USART2 与同一块 ESP32-C3 通信，避免升级前后切换物理接线。USART1 可继续作为本地调试输出，但不能与 C3 升级帧共享同一接收状态机。

第一版参数：

- 115200 baud、8N1。
- Bootloader 主动请求，ESP32-C3 按请求返回；禁止无流控连续推送整个镜像。
- 建议每块 256 字节。
- 数据定位使用 32 位 offset，不继续依赖会回绕的 8 位序号。
- 每个请求带事务或请求编号；响应必须回显编号和 offset。
- 每个数据块使用 CRC-16/CCITT-FALSE：多项式 `0x1021`、初值 `0xFFFF`、不反射、最终异或 `0x0000`；整包有效载荷使用固件头中的 CRC32。
- 单次请求超时初值为 1 秒，同一块最多重试 3 次。
- 相同 offset 的重复请求必须返回完全相同的数据，保证请求幂等。
- 长度、offset、加法溢出和分区边界必须在写 Flash 前检查。

用于第一阶段测试的 PC Python 工具应模拟 ESP32-C3 的“被请求方”，而不是继续主动向 Bootloader 推送全部数据。这样测试协议与最终 C3 行为一致。

## 11. STM32 升级状态机

升级状态分为：

```text
IDLE -> PENDING -> WRITING -> VERIFYING -> VALID
```

状态页写入采用可检测撕裂写的记录结构，并遵循 Flash 位只能从 1 写成 0 的约束。记录包含 magic、格式版本、事务状态、目标版本、长度、CRC 和记录自身校验。状态转换必须先写数据字段，再最后写提交标记。

具体行为：

### IDLE

- OTA 请求页为空。
- 固件头、向量表和必要边界检查通过时跳转 App。
- 检查失败时停留在 Boot 恢复模式。

### PENDING

- App 只在 C3 已报告 READY 后写入请求记录并复位。
- Boot 向 C3 查询固件信息，核对协议版本、target、版本、长度和 CRC。
- 若 C3 暂时不可用且事务尚未进入 WRITING，清除本次请求并继续启动仍完整的旧 App；C3 恢复后可以重新通知。
- 所有条件通过后，Boot 先可靠提交 WRITING，再允许擦除任何 App 页。

### WRITING

- 旧 App 已不再被视为可启动镜像。
- Boot 先写相对 offset `0x400` 之后的页，最后写 `0x000–0x3FF` 的第一页。
- 第一页无需长期占用 STM32 RAM，可在最后单独向 C3 请求。
- 断电重启后不跳 App；重新向 C3 获取同一版本并从头烧写。
- 若 C3 不可用，停留恢复模式并周期重试，同时保留本地串口救援能力。

### VERIFYING

- 所有数据写完后，从 STM32 Flash 回读固件头和有效载荷。
- 核对 header CRC、target、版本、长度、MSP、Reset_Handler 和 payload CRC32。
- 任一检查失败都返回 WRITING/失败恢复路径，不提交有效状态。

### VALID

- 先提交升级成功状态，再清除 OTA 请求。
- 通知 C3 升级成功；C3 是否立即删除缓存由策略决定，第一版保留到新 App 成功运行并上报版本后再清理。
- Boot 在跳转前关闭所用中断、清理相关挂起位，并将控制权交给 App；App 自己设置 VTOR。

## 12. 断电与异常安全不变量

必须始终满足：

1. 在 WRITING 状态落盘之前，Boot 不擦除 App。
2. 一旦进入 WRITING，Boot 不再因为看到旧 magic 或旧向量表而跳转 App。
3. 固件未完整下载并通过 C3 SHA-256 校验时，C3 不报告 READY。
4. 固件未在 STM32 回读并通过 CRC32 校验时，Boot 不提交 VALID。
5. 状态记录损坏或语义矛盾时选择恢复模式，不猜测为升级成功。
6. STM32 写入失败、超时或 CRC 错误不能清除恢复所需的 C3 缓存。
7. 固件第一页最后写；即使最后一页写入被打断，事务状态仍阻止跳转。

本方案不承诺保留旧 App。进入 WRITING 后如果升级最终无法完成，设备必须依靠仍受保护的 Bootloader、ESP32-C3 缓存或本地串口救援恢复。

## 13. 安全模型

第一版防护目标是防传输错误和误刷：

- HTTPS 且验证服务器证书。
- C3 校验下载长度和 SHA-256。
- C3 与 STM32 都校验 target 和版本。
- STM32 对写入数据做 CRC32 回读校验。
- 默认拒绝版本小于或等于当前版本的镜像。

第一版不抵御云端账号、服务器或 manifest 被攻击者控制的情况。后续版本使用离线私钥对 manifest 或固件摘要签名，设备只保存公钥。私钥不得进入 ESP、STM32、仓库或构建日志。

开发期间如需降级，应使用物理按键或仅调试构建可用的显式维护模式，不能在正式逻辑中全局关闭防回退。

## 14. 分阶段实施

### 阶段 A：建立可回退的基线

1. 保存 C3 当前 `AT+GMR` 和 `AT+CMD` 输出，但不记录网络凭据。
2. 使用只读 Flash ID 命令确认容量。
3. 备份当前 C3 Flash，记录恢复烧录方式。
4. 重新构建当前 STM32 Boot 和 App，记录可靠的 map、ROM 大小和地址基线。

### 阶段 B：先打通 STM32 Boot/App 内存布局

1. 收紧 Boot 链接区并预留两个状态页。
2. App 重定位到 `0x08004100`，设置 VTOR。
3. 生成带 256 字节头的固件包。
4. 验证 Boot 跳转、SysTick、USART 和全部已用中断。

### 阶段 C：单 App 区协议与断电恢复

1. Python 工具模拟 C3 请求响应协议。
2. Boot 改为 offset 分块读取和第一页最后写。
3. 实现事务记录、边界检查和回读 CRC。
4. 完成串口错误与掉电矩阵测试。

### 阶段 D：自定义 ESP-AT

1. 安装与所选 ESP-AT 版本匹配的 ESP-IDF 环境。
2. 先编译并运行未修改的 ESP-AT，验证现有命令兼容性。
3. 以外部自定义组件方式注册新命令，不直接修改官方核心组件。
4. 增加 `stm32_fw`、`stm32_meta` 分区。
5. 先从电脑局域网 HTTP 服务下载，再升级为 HTTPS。

### 阶段 E：系统集成与云端

1. App 查询 C3 READY、写请求并复位。
2. Boot 从 C3 缓存自动升级。
3. 新 App 上报运行版本，C3 再确认清理旧缓存。
4. MQTT 只发送更新通知；HTTPS 提供 manifest 和固件。
5. 最后增加数字签名与 ESP32-C3 自身 OTA。

## 15. 验证矩阵

至少覆盖：

- Boot 正常跳转旧 App。
- manifest target、版本、长度、SHA-256 各自错误。
- C3 下载中断、重启、断网和服务器返回非 2xx。
- STM32 请求或响应丢失、重复、错序、CRC 错误和超时。
- 写入第一个非首页前、写入中间页、写入第一页、校验前、提交状态时分别断电。
- C3 与 STM32 分别单独复位和同时断电。
- 升级失败后通过 C3 缓存重试。
- C3 不可用时，PENDING 阶段仍可启动旧 App；WRITING 阶段绝不跳残缺 App。
- 新 App 启动后 USART2、SysTick 和其他中断工作正常。
- 旧版本、同版本和错误 target 均被拒绝。
- 本地串口救援路径可恢复设备。

## 16. 完成标准

第一版只有同时满足以下条件才算完成：

1. C3 重启后仍能报告已验证的缓存固件。
2. STM32 可从 C3 自动完成单 App 区升级。
3. 验证矩阵中的所有断电点均不会越过 Boot 跳入残缺 App。
4. 升级失败后无需重新烧录 Bootloader 即可恢复。
5. 现有 ESP-AT Wi-Fi、MQTT、天气和时间命令保持兼容。
6. Boot 和 App 的最新构建均为 0 error、0 warning，且 map 地址与本设计一致。
7. 源码、日志、文档和提交历史不包含任何真实凭据。
