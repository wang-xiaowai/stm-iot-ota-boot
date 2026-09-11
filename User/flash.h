#ifndef _FLASH_H_
#define _FLASH_H_

#include "stm32f10x.h"                  // Device header
#include "ota_image.h"

/*
 * 这些地址共同描述 STM32F103C8 的 64KB Flash 分区。
 * 名称带 END 的地址采用“左闭右开”规则：END 本身不属于前一个区域。
 */
#define BOOT_ADDR_END             0x08003800UL /* Boot 允许使用到 0x080037FF */
#define OTA_TRANSACTION_ADDR      0x08003800UL /* 预留 1KB，后续记录升级进度 */
#define OTA_TRANSACTION_ADDR_END  0x08003C00UL
#define OTA_REQUEST_ADDR          0x08003C00UL /* 预留 1KB，保存进入升级的请求标志 */
#define OTA_REQUEST_ADDR_END      0x08004000UL
#define APP_HEADER_ADDR           0x08004000UL /* 整个升级包从这里开始写入 */
#define APP_VECTOR_ADDR           (APP_HEADER_ADDR + OTA_IMAGE_HEADER_SIZE) /* App 实际入口 0x08004100 */
#define APP_ADDR_END              0x08010000UL /* 64KB Flash 的末尾后一地址 */

/* 兼容现有升级代码名称，后续状态机统一改用语义更明确的新名称。 */
#define APP_ADDR          APP_HEADER_ADDR
#define OTA_FLAG_ADDR     OTA_REQUEST_ADDR
#define OTA_FLAG_ADDR_END OTA_REQUEST_ADDR_END
#define OTA_FLAG_MAGIC  		0xA5A5A5A5 /* 该值存在时，复位后 Boot 不自动跳转 App */

/* 兼容现有代码名称；固件格式的唯一数值来源在 ota_image.h。 */
#define FW_MAGIC       OTA_IMAGE_MAGIC
#define FW_HEADER_SIZE OTA_IMAGE_HEADER_SIZE

#define PAGE_SIZE	0x400 /* STM32F103C8 中密度器件每个 Flash 页为 1KB */

/* 写入并逐字节回读校验；成功返回 1，任何越界或 Flash 错误返回 0。 */
uint8_t flash_write_data(uint32_t add,const volatile uint8_t* data,uint32_t len);
void flash_write_begin(void);
uint8_t flash_clear_flag(uint32_t add);

/*
 * 诊断版接口：执行动作和 flash_clear_flag() 完全相同，但会额外返回
 * STM32 标准外设库的原始 FLASH_Status，便于区分擦除完成、写保护和超时。
 * 正常升级代码仍调用上面的简单接口，不需要了解这些底层状态。
 */
uint8_t flash_clear_flag_with_status(uint32_t add,uint32_t *raw_status);
uint32_t flash_calc_crc(uint32_t add,uint32_t len);

#endif
