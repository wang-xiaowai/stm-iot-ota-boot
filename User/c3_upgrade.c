#include "c3_upgrade.h"
#include "boot_image.h"
#include "boot_diagnostics.h"
#include "flash.h"
#include "ota_transaction.h"
#include "ota_transport.h"
#include "ota_transport_protocol.h"

/* 核对本次 ESP 缓存与已经写入的镜像身份。 */
static uint8_t app_image_matches_info(const ota_transport_info_t *info)
{
	uint32_t payload_size;
	if(info==0 || !app_image_is_valid())
		return 0U;
	payload_size=flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_PAYLOAD_SIZE_OFFSET);
	if(flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_FW_VERSION_OFFSET)
		!=info->firmware_version)
		return 0U;
	if(OTA_IMAGE_HEADER_SIZE+payload_size!=info->total_size)
		return 0U;
	if(flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_PAYLOAD_CRC32_OFFSET)
		!=info->payload_crc32)
		return 0U;
	return 1U;
}

/* INFO 查询也允许重试，避免 C3 刚启动、第一条命令没有及时处理就误判失败。 */
static uint8_t c3_query_info_with_retry(ota_transport_info_t *info)
{
	uint8_t attempt;
	ota_transport_result_t result;
	for(attempt=0U;attempt<STMOTA_REQUEST_MAX_RETRY;attempt++)
	{
		result=ota_transport_get_info(&c3_transport_usart,info);
		if(result==OTA_TRANSPORT_OK)
			return 1U;
	}
	return 0U;
}

/*
 * 下载 [range_begin, range_end) 这段固件包。
 * 同一逻辑块重试时 request_id 和 offset 均保持不变，C3 因而可以安全地重复回答。
 */
static uint8_t c3_download_range(uint32_t range_begin,uint32_t range_end,
	uint16_t chunk_size,uint32_t *request_id,uint8_t *block)
{
	uint32_t offset=range_begin;
	uint32_t remaining;
	uint16_t length;
	uint8_t attempt;
	ota_transport_result_t result;

	if(request_id==0 || block==0 || range_begin>range_end)
		return 0U;
	while(offset<range_end)
	{
		remaining=range_end-offset;
		length=(remaining<chunk_size) ? (uint16_t)remaining : chunk_size;
		result=OTA_TRANSPORT_TIMEOUT;
		for(attempt=0U;attempt<STMOTA_REQUEST_MAX_RETRY;attempt++)
		{
			result=ota_transport_read_block(&c3_transport_usart,*request_id,
				offset,length,block);
			if(result==OTA_TRANSPORT_OK)
				break;
		}
		if(result!=OTA_TRANSPORT_OK)
			return 0U;

		/* 串口块已经校验正确后才写 Flash；写后回读不一致也会立即停止。 */
		if(!flash_write_data(APP_HEADER_ADDR+offset,block,length))
			return 0U;
		offset+=length;
		(*request_id)++;
#if BOOT_OTA_FAILPOINT == BOOT_OTA_FAILPOINT_MID_WRITE
		if(range_begin==PAGE_SIZE
			&& offset>=PAGE_SIZE+(4U*STMOTA_DEFAULT_CHUNK_SIZE))
			ota_test_failpoint(BOOT_OTA_FAILPOINT_MID_WRITE);
#endif
	}
	return 1U;
}

/*
 * 按“第 0 页最后写”的固定顺序下载完整包：
 *   先写 offset 0x400 到文件末尾；
 *   最后才写 offset 0 到第 0 页末尾。
 * 这样大部分升级时间里，Flash 中都不会提前出现新固件的 magic 和向量表。
 */
static uint8_t c3_download_image(const ota_transport_info_t *info)
{
	uint8_t block[STMOTA_MAX_CHUNK_SIZE];
	uint32_t request_id=0U;
	uint32_t first_page_end;
	uint16_t chunk_size;

	if(info==0)
		return 0U;
	/*
	 * STM32F1 只能按 16 位半字写 Flash。除一个范围的最后一块外，块长必须为偶数，
	 * 所以建议长度为奇数时向下取偶数；长度 1 无法保持后续地址对齐，直接拒绝。
	 */
	chunk_size=info->chunk_size;
	if((chunk_size & 1U)!=0U)
		chunk_size--;
	if(chunk_size<2U || chunk_size>STMOTA_MAX_CHUNK_SIZE)
		return 0U;

	flash_write_begin();
	if(info->total_size>PAGE_SIZE)
	{
		if(!c3_download_range(PAGE_SIZE,info->total_size,chunk_size,
			&request_id,block))			//从PAGE_SIZE写到total_size（第1页到最后一页）
			return 0U;
	}
	first_page_end=(info->total_size<PAGE_SIZE) ? info->total_size : PAGE_SIZE;
	return c3_download_range(0U,first_page_end,chunk_size,&request_id,block);			//最后再写第0页
}

/* C3 模块只负责 ESP 拉取，返回值交给主流程处理。 */
uint8_t c3_upgrade_run(void)
{
	ota_transport_info_t info;		//c3里面的缓存
	ota_transaction_info_t transaction;		//app事务页的缓存
	uint8_t has_transaction;
	uint8_t unfinished;
	//查询上次状态
	has_transaction=ota_transaction_load_latest(&transaction);
	unfinished=has_transaction && ota_transaction_is_unfinished(&transaction);
	/* 无缓存或查询失败只返回主流程，由主流程进入 IAP，不能按历史 VALID 启动 App。 */
	if(!ota_transport_begin(&c3_transport_usart) || !c3_query_info_with_retry(&info))
		return 0U;
	/* 缓存存在且与已完成事务、实际镜像都一致时，确认本次 C3 镜像已经就绪。 */
	if(has_transaction && transaction.state==OTA_TRANSACTION_STATE_VALID
		&& transaction.firmware_version==info.firmware_version
		&& transaction.total_size==info.total_size
		&& transaction.payload_crc32==info.payload_crc32
		&& app_image_matches_info(&info))
		return 1U;
	if(unfinished)
	{
		/* 断电恢复只能继续同一份缓存，任何摘要不同都留在 Boot 等待人工救援。 */
		if(transaction.firmware_version!=info.firmware_version
			|| transaction.total_size!=info.total_size
			|| transaction.payload_crc32!=info.payload_crc32)
			return 0U;

		if(transaction.state==OTA_TRANSACTION_STATE_VERIFYING)
		{
			/* 上次可能只是在完整回读时复位；镜像已完整就不必重新擦写。 */
			if(app_image_matches_info(&info))			//比较当前app信息跟c3缓存的信息
			{
				if(!ota_transaction_append_state(OTA_TRANSACTION_STATE_VALID))
					return 0U;
				return 1U;
			}
			/*
			 * VERIFYING 但回读失败，说明镜像并不完整。此时旧 App 已不可用，
			 * 可以安全地重新建立 WRITING 记录，再从同一 C3 缓存完整下载。
			 */
			if(!ota_transaction_start(info.firmware_version,info.total_size,
				info.payload_crc32))
				return 0U;
		}
	}
	else
	{
		/* 正常升级时禁止降级或重复刷相同版本；无有效 App 时允许救援写入。 */
		if(app_image_is_valid()
			&& info.firmware_version<=flash_read_le32(
				APP_HEADER_ADDR+OTA_IMAGE_FW_VERSION_OFFSET))
			return 0U;
		/* WRITING 必须先可靠提交，下面的下载函数才有权限擦除 App 页。 */
		if(!ota_transaction_start(info.firmware_version,info.total_size,
			info.payload_crc32))
			return 0U;
	}
	ota_test_failpoint(BOOT_OTA_FAILPOINT_WRITING_COMMITTED);

	if(!c3_download_image(&info))
		return 0U;
	if(!ota_transaction_append_state(OTA_TRANSACTION_STATE_VERIFYING))
		return 0U;
	ota_test_failpoint(BOOT_OTA_FAILPOINT_VERIFYING_COMMITTED);
	if(!app_image_matches_info(&info))
		return 0U;
	if(!ota_transaction_append_state(OTA_TRANSACTION_STATE_VALID))
		return 0U;
	return 1U;
}
