#ifndef OTA_IMAGE_H_
#define OTA_IMAGE_H_

#include <stdint.h>

/*
 * 固件包从 APP_ADDR 开始，前 256 字节是与编译器结构体布局无关的固定格式头。
 * Boot 必须按下面的偏移逐字段读取，不能把 Flash 地址强转为 C 结构体。
 *
 * STM32 内部 Flash 布局（64KB）：
 *   0x08000000 ~ 0x080037FF：Boot 程序，最多 14KB
 *   0x08003800 ~ 0x08003BFF：升级事务状态页（后续断电保护使用）
 *   0x08003C00 ~ 0x08003FFF：升级请求标志页
 *   0x08004000 ~ 0x080040FF：下面定义的 256 字节固件头
 *   0x08004100 ~ 0x0800FFFF：真正的 App 向量表和程序代码
 */
#define OTA_IMAGE_MAGIC                 0x4A4C4657UL /* ASCII 可理解为项目专用的固件身份标记 */
#define OTA_IMAGE_HEADER_VERSION        1U          /* 当前固件头格式为第 1 版 */
#define OTA_IMAGE_HEADER_SIZE           0x100U      /* 固定占用 256 字节 */
#define OTA_IMAGE_MAX_TOTAL_SIZE        0xC000UL
#define OTA_IMAGE_MAX_PAYLOAD_SIZE      (OTA_IMAGE_MAX_TOTAL_SIZE - OTA_IMAGE_HEADER_SIZE)

#define OTA_IMAGE_TARGET_NAME           "stm32f103c8-dashboard-v1"
/* CRC-32/ISO-HDLC(OTA_IMAGE_TARGET_NAME 的 UTF-8 字节)。 */
#define OTA_IMAGE_TARGET_ID             0x8A122940UL

/* 每个 OFFSET 表示该字段距离 0x08004000 的字节数，所有多字节整数均为小端。 */
#define OTA_IMAGE_MAGIC_OFFSET          0U		
#define OTA_IMAGE_HEADER_VERSION_OFFSET 4U
#define OTA_IMAGE_HEADER_SIZE_OFFSET    6U
#define OTA_IMAGE_TARGET_ID_OFFSET      8U
#define OTA_IMAGE_FW_VERSION_OFFSET     12U
#define OTA_IMAGE_PAYLOAD_SIZE_OFFSET   16U
#define OTA_IMAGE_PAYLOAD_CRC32_OFFSET  20U			//整个 App 程序crc
#define OTA_IMAGE_HEADER_CRC32_OFFSET   252U		//版本、长度、目标型号、payload CRC 等信息的crc（包头 CRC32）
																								//uint32占四个字节，256-4	写在固件头的最末端
/* CRC-32/ISO-HDLC 的反射多项式、初值与最终异或值。 */
#define OTA_IMAGE_CRC32_POLY_REFLECTED  0xEDB88320UL
#define OTA_IMAGE_CRC32_INIT            0xFFFFFFFFUL
#define OTA_IMAGE_CRC32_XOR_OUT         0xFFFFFFFFUL

#endif
