#ifndef OTA_TRANSPORT_PROTOCOL_H_
#define OTA_TRANSPORT_PROTOCOL_H_

#include "ota_image.h"

/*
 * STMOTA 是 STM32 Boot 与 ESP32-C3 缓存端之间的串口协议。
 *
 * 这里先只保存“协议双方必须共同知道”的常量，不放 UART 寄存器操作。
 * 这样以后把测试端从电脑 Python 换成 ESP32-C3 时，数据格式不需要重写。
 */
#define STMOTA_PROTOCOL_VERSION       1U
#define STMOTA_TARGET_ID              OTA_IMAGE_TARGET_ID
#define STMOTA_MAX_IMAGE_SIZE         OTA_IMAGE_MAX_TOTAL_SIZE

/*
 * 每次最多请求 256 字节。STM32 的 Flash 页为 1024 字节，因此完整一页正好分 4 块。
 * Boot 主动一块一块请求，可避免 ESP 连续发送导致 STM32 只有 1KB 的缓冲区溢出。
 */
#define STMOTA_DEFAULT_CHUNK_SIZE     256U
#define STMOTA_MAX_CHUNK_SIZE         256U
#define STMOTA_REQUEST_MAX_RETRY      3U
#define STMOTA_RESPONSE_TIMEOUT_MS    1000U
#define STMOTA_INFO_TOTAL_TIMEOUT_MS 20000U

/* CRC-16/CCITT-FALSE：不反射、无最终异或；CRC 只覆盖本次响应的二进制 payload。 */
#define STMOTA_CRC16_POLY             0x1021U
#define STMOTA_CRC16_INIT             0xFFFFU

/* Boot 发出的文本命令。命令始终以 CRLF 结束。 */
#define STMOTA_INFO_COMMAND           "AT+STMOTAINFO?\r\n"
#define STMOTA_READ_COMMAND_PREFIX    "AT+STMOTAREAD="

/* ESP/Python 返回的文本头；真正固件数据在 STMOTADATA 这一行之后。 */
#define STMOTA_INFO_RESPONSE_PREFIX   "+STMOTAINFO:"
#define STMOTA_DATA_RESPONSE_PREFIX   "+STMOTADATA:"
#define STMOTA_RESPONSE_SUFFIX        "\r\nOK\r\n"

#endif

