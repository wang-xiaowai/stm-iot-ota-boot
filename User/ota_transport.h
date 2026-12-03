#ifndef OTA_TRANSPORT_H_
#define OTA_TRANSPORT_H_

#include "stm32f10x.h"
#include "usart.h"

/* C3 的 INFO 应答中，Boot 真正需要保存的固件摘要。 */
typedef struct
{
	uint32_t firmware_version;
	uint32_t total_size;
	uint32_t payload_crc32;
	uint16_t chunk_size;
}ota_transport_info_t;

/*
 * 返回值分开描述失败原因，后面做真机日志时才能区分：
 * 是 C3 没回复、格式不对、响应串包，还是数据本身的 CRC 错了。
 */
typedef enum
{
	OTA_TRANSPORT_OK=0,
	OTA_TRANSPORT_TIMEOUT,
	OTA_TRANSPORT_BAD_FORMAT,
	OTA_TRANSPORT_MISMATCH,
	OTA_TRANSPORT_BAD_CRC,
	OTA_TRANSPORT_BAD_ARGUMENT,
	OTA_TRANSPORT_BUSY
}ota_transport_result_t;

/*
 * 切换到 Boot 主动查询模式：初始化串口、关闭旧救援帧中断，并准备毫秒超时。
 * 正式路径传入 c3_transport_usart，它映射到 USART2/PA2/PA3。
 */
uint8_t ota_transport_begin(usart_t *port);

/* 发送 AT+STMOTAINFO?，并严格解析 C3 已缓存固件的摘要。 */
ota_transport_result_t ota_transport_get_info(usart_t *port,
	ota_transport_info_t *info);

/* 总预算内完成 INFO 握手；BUSY 后先等旧命令终态，再重新发送 INFO。 */
ota_transport_result_t ota_transport_get_info_ready(usart_t *port,
	ota_transport_info_t *info,void (*report)(ota_transport_result_t));

/*
 * 请求完整固件包中的一块。只有 id、offset、length、CRC 和结尾全部正确，
 * 才把结果报告为成功。payload 内可以出现 0x00、换行或字符串 OK。
 */
ota_transport_result_t ota_transport_read_block(usart_t *port,
	uint32_t request_id,uint32_t offset,uint16_t length,uint8_t *buffer);

/* 给调试输出使用，返回短小的英文标识；不依赖 printf，可减少 Boot 体积。 */
const char *ota_transport_result_name(ota_transport_result_t result);

#endif
