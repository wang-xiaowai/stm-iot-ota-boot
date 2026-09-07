#include "stm32f10x.h"                  // Device header
#include "flash.h"
#include "usart.h"
#include "ota_transaction.h"
#include "ota_transport.h"
#include "ota_transport_protocol.h"

typedef void(*PFunc)(void);

/*
 * 下面 3 个变量只在一次升级过程中使用：
 * total_len   ：PC 将要发送的完整固件包长度（包含 256 字节固件头）。
 * write_add   ：下一批数据应写入 STM32 Flash 的地址。
 * expected_seq：下一帧应该携带的序号，用来识别丢包和重复包。
 */
static uint32_t total_len=0;
static uint32_t write_add=0;
static uint8_t  expected_seq=0;

/*
 * 固件头统一使用“小端”保存整数，例如 0x12345678 在 Flash 中依次为
 * 78 56 34 12。逐字节组合可避免 C 结构体对齐和编译器差异。
 */
static uint16_t flash_read_le16(uint32_t address)
{
	const volatile uint8_t *p=(const volatile uint8_t *)address;
	return (uint16_t)p[0] | ((uint16_t)p[1]<<8);
}

static uint32_t flash_read_le32(uint32_t address)
{
	const volatile uint8_t *p=(const volatile uint8_t *)address;
	return (uint32_t)p[0] | ((uint32_t)p[1]<<8) |
		((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24);
}

static uint8_t app_image_is_valid(void)
{
	uint32_t payload_size;
	uint32_t payload_end;
	uint32_t msp;
	uint32_t reset;

	/* 第 1 层：确认这是本项目约定的固件包，而不是随机 Flash 数据。 */
	if(flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_MAGIC_OFFSET)!=OTA_IMAGE_MAGIC)
		return 0;
	/* 固件头格式以后可能升级；Boot 只接收自己认识的第 1 版格式。 */
	if(flash_read_le16(APP_HEADER_ADDR+OTA_IMAGE_HEADER_VERSION_OFFSET)!=OTA_IMAGE_HEADER_VERSION)
		return 0;
	if(flash_read_le16(APP_HEADER_ADDR+OTA_IMAGE_HEADER_SIZE_OFFSET)!=OTA_IMAGE_HEADER_SIZE)
		return 0;
	/* 防止把其他产品、其他芯片的固件误刷到本设备。 */
	if(flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_TARGET_ID_OFFSET)!=OTA_IMAGE_TARGET_ID)
		return 0;
	/* 先校验固件头本身，确保后面读出的版本号、长度和 CRC 都可信。 */
	if(flash_calc_crc(APP_HEADER_ADDR,OTA_IMAGE_HEADER_CRC32_OFFSET)!=
		flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_HEADER_CRC32_OFFSET))
		return 0;

	/* 第 2 层：检查真正 App 程序的长度和 CRC，判断代码是否完整。 */
	payload_size=flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_PAYLOAD_SIZE_OFFSET);
	/* 向量表至少需要 MSP 和 Reset_Handler 两个 32 位入口，所以不能小于 8 字节。 */
	if(payload_size<8 || payload_size>OTA_IMAGE_MAX_PAYLOAD_SIZE)
		return 0;
	payload_end=APP_VECTOR_ADDR+payload_size;
	/* 同时检查加法溢出和 64KB Flash 上边界，绝不允许越过 App 区。 */
	if(payload_end<APP_VECTOR_ADDR || payload_end>APP_ADDR_END)
		return 0;
	if(flash_calc_crc(APP_VECTOR_ADDR,payload_size)!=
		flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_PAYLOAD_CRC32_OFFSET))
		return 0;

	/*
	 * 第 3 层：检查 Cortex-M3 向量表。
	 * 第一个字是启动后的主栈指针 MSP，必须落在本芯片 20KB SRAM 内且 8 字节对齐。
	 */
	msp=flash_read_le32(APP_VECTOR_ADDR);
	if(msp<0x20000000UL || msp>0x20005000UL || (msp & 7U)!=0)
		return 0;
	/* 第二个字是复位入口。最低位必须为 1，表示 Cortex-M 的 Thumb 指令状态。 */
	reset=flash_read_le32(APP_VECTOR_ADDR+4U);
	if((reset & 1U)==0)
		return 0;
	reset&=~1UL;
	if(reset<APP_VECTOR_ADDR || reset>=payload_end)
		return 0;

	return 1;
}

/*
 * 除了做完整固件校验，还要确认 Flash 里的版本、总长度和 payload CRC
 * 与本次 C3 INFO 完全相同，防止把旧响应或另一份固件误当成本次升级成功。
 */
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

void jump_to_app(void)
{
	uint32_t msp;
	PFunc reset;
	uint32_t i;

	/* 任意一项校验失败都留在 Boot，等待重新升级，不能跳进损坏的 App。 */
	if(!app_image_is_valid())
		return;
	msp=flash_read_le32(APP_VECTOR_ADDR);
	reset=(PFunc)flash_read_le32(APP_VECTOR_ADDR+4U);

	/* 先移除 Boot 遗留中断源，避免恢复 PRIMASK 后进入错误的中断入口。 */
	USART_ITConfig(update_usart.usart,USART_IT_RXNE,DISABLE);
	__disable_irq();
	SysTick->CTRL=0;
	SysTick->LOAD=0;
	SysTick->VAL=0;
	for(i=0;i<8;i++)
	{
		NVIC->ICER[i]=0xFFFFFFFFUL;
		NVIC->ICPR[i]=0xFFFFFFFFUL;
	}
	SCB->ICSR=SCB_ICSR_PENDSTCLR_Msk | SCB_ICSR_PENDSVCLR_Msk;
	/* 告诉内核：从现在开始，中断向量表位于 App 的 0x08004100。 */
	SCB->VTOR=APP_VECTOR_ADDR;
	/* 装载 App 自己的栈顶，再调用它的 Reset_Handler，效果接近一次正常复位启动。 */
	__set_MSP(msp);
	/* Cortex-M 复位默认 PRIMASK=0，App 启动代码也按这个前提运行。 */
	__enable_irq();
	reset();
}

/* INFO 查询也允许重试，避免 C3 刚启动、第一条命令没有及时处理就误判失败。 */
static uint8_t c3_query_info_with_retry(ota_transport_info_t *info)
{
	uint8_t attempt;
	for(attempt=0U;attempt<STMOTA_REQUEST_MAX_RETRY;attempt++)
	{
		if(ota_transport_get_info(&c3_transport_usart,info)==OTA_TRANSPORT_OK)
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
			&request_id,block))
			return 0U;
	}
	first_page_end=(info->total_size<PAGE_SIZE) ? info->total_size : PAGE_SIZE;
	return c3_download_range(0U,first_page_end,chunk_size,&request_id,block);
}

static uint8_t transaction_is_unfinished(const ota_transaction_info_t *transaction)
{
	return transaction!=0
		&& (transaction->state==OTA_TRANSACTION_STATE_WRITING
			|| transaction->state==OTA_TRANSACTION_STATE_VERIFYING);
}

/*
 * 执行一次 C3 拉取升级。成功时 jump_to_app() 不会返回；返回 0 表示本轮失败，
 * 调用者必须保留事务记录并进入本地救援，绝不能因为失败而清除 WRITING。
 */
static uint8_t run_c3_upgrade(void)
{
	ota_transport_info_t info;
	ota_transaction_info_t transaction;
	uint8_t has_transaction;
	uint8_t unfinished;

	has_transaction=ota_transaction_load_latest(&transaction);
	unfinished=has_transaction && transaction_is_unfinished(&transaction);
	if(!ota_transport_begin(&c3_transport_usart))
		return 0U;
	if(!c3_query_info_with_retry(&info))
		return 0U;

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
			if(app_image_matches_info(&info))
			{
				if(!ota_transaction_append_state(OTA_TRANSACTION_STATE_VALID))
					return 0U;
				if(!flash_clear_flag(OTA_REQUEST_ADDR))
					return 0U;
				jump_to_app();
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

	if(!c3_download_image(&info))
		return 0U;
	if(!ota_transaction_append_state(OTA_TRANSACTION_STATE_VERIFYING))
		return 0U;
	if(!app_image_matches_info(&info))
		return 0U;
	if(!ota_transaction_append_state(OTA_TRANSACTION_STATE_VALID))
		return 0U;
	if(!flash_clear_flag(OTA_REQUEST_ADDR))
		return 0U;
	jump_to_app();
	return 1U;
}

void process_frame(void)
{
	/*
	 * 升级协议分 3 步：START 告知总长 -> DATA 分块写入 -> END 做整包校验。
	 * 每一帧处理完都会回复 ACK(0x06) 或 NACK(0x15)，发送端据此决定是否重发。
	 */
    switch(usart_data.cmd)
    {																								 //[LEN_L][LEN_H]
		/* START 的 DATA 长度固定为 8：4 字节总长度 + 4 字节版本号。 */
		case CMD_START:			// [AA][55][CMD_START][0x08][0x00][total_len(4B)][version(4B)][CHK]
				{
					uint32_t update_ver;
					uint32_t fw_magic;
					uint32_t fw_version;
					ota_transaction_info_t rescue_transaction;
					uint8_t rescue_is_recovery;
					if(usart_data.lenth!=8U)
					{
						NACK();
						break;
					}
					/* 新一轮升级从第 0 个数据块开始。 */
					expected_seq=0;
            total_len = (uint32_t)rxbuf[0] | (uint32_t)rxbuf[1]<<8 | (uint32_t)rxbuf[2]<<16 | (uint32_t)rxbuf[3]<<24;
					update_ver = (uint32_t)rxbuf[4] | (uint32_t)rxbuf[5]<<8 | (uint32_t)rxbuf[6]<<16 | (uint32_t)rxbuf[7]<<24;
					/* 固件包不能为空，也不能超过 0x08004000~0x08010000 的 App 区。 */
					if(total_len<(OTA_IMAGE_HEADER_SIZE+8U)
						|| total_len>(APP_ADDR_END-APP_ADDR)) { NACK(); break; }
					fw_magic=flash_read_le32(APP_HEADER_ADDR);		//现有的旧固件，不是要升级的固件
					fw_version=flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_FW_VERSION_OFFSET);
					rescue_is_recovery=ota_transaction_load_latest(&rescue_transaction)
						&& transaction_is_unfinished(&rescue_transaction);
					/*
					 * 正常情况下只允许版本号变大。若上次升级中途断电，则必须允许电脑
					 * 重新发送同版本，否则新包头已经写入后会把唯一的救援通路堵死。
					 */
						if(!rescue_is_recovery && fw_magic==FW_MAGIC
							&& update_ver<=fw_version)
						{
							NACK();
							break;
						}
					/*
					 * 旧救援协议的 START 没带 payload CRC，只能暂存 0；但 WRITING 仍必须
					 * 在擦 App 前提交，从而保证救援升级中途断电时 Boot 不会跳残缺 App。
					 */
					if(!ota_transaction_start(update_ver,total_len,0U))
					{
						NACK();
						break;
					}
            write_add = APP_ADDR;
            flash_write_begin();
            ACK();
            break;
				}
		/* 固件头已经是整包开头，所以第 0 个 DATA 块自然会先写入 magic、版本等字段。 */
		case CMD_DATA:			// [AA][55][CMD_DATA][LEN_L][LEN_H][seq][固件数据...][CHK]
				{
						if(usart_data.lenth<2U || total_len==0U
							|| write_add>APP_ADDR+total_len
							|| usart_data.lenth-1U>APP_ADDR+total_len-write_add)
						{
							NACK();
							break;
						}
						if(expected_seq==rxbuf[0])		// 序号正确：写入本块并等待下一序号
						{
							if(!flash_write_data(write_add,rxbuf+1,usart_data.lenth-1U))
							{
								NACK();
								break;
							}
							write_add += usart_data.lenth-1;
							expected_seq++;
							ACK();
						}else if(expected_seq>rxbuf[0])			// 序号偏小：该块已收过，只回 ACK，不重复写 Flash
						{
							ACK();
						}else			// 序号偏大：中间发生丢包，回 NACK 要求发送端重试
						{
							NACK();
						}
            break;
				}																					//[LEN_L][LEN_H]
		/* END 的 DATA 长度固定为 4，只携带完整固件包的 CRC32。 */
		case CMD_END:			 // [AA][55][CMD_END][0x04][0x00][crc32(4B)][CHK]
				{
						if(usart_data.lenth!=4U || write_add!=APP_ADDR+total_len)
						{
							NACK();
							break;
						}
						uint32_t rx_crc=(uint32_t)rxbuf[0] | (uint32_t)rxbuf[1]<<8 | (uint32_t)rxbuf[2]<<16| (uint32_t)rxbuf[3]<<24;
						/* 数据写完后先进入 VERIFYING，再做整包 CRC 和固件头/向量表校验。 */
						if(!ota_transaction_append_state(OTA_TRANSACTION_STATE_VERIFYING))
						{
							NACK();
							break;
						}
						if(flash_calc_crc(APP_ADDR,total_len)==rx_crc
							&& app_image_is_valid()
							&& ota_transaction_append_state(OTA_TRANSACTION_STATE_VALID)
							&& flash_clear_flag(OTA_FLAG_ADDR))
						{ 
							ACK();
							jump_to_app(); 
						}
            else NACK();
            break;
				}
    }
}

int main()
{
	ota_transaction_info_t transaction;
	uint8_t unfinished;

	/* USART1：PA9(TX)、PA10(RX)、115200；开始时先不打开旧帧接收中断。 */
	usart_init(&update_usart);
	unfinished=ota_transaction_load_latest(&transaction)
		&& transaction_is_unfinished(&transaction);

	/*
	 * 有升级请求，或者上次已进入 WRITING/VERIFYING 后断电，都先尝试从 C3 恢复。
	 * C3 查询失败不会擦除旧 App；若已是未完成事务，也绝不会绕过状态跳 App。
	 */
	if((*(volatile uint32_t*)OTA_FLAG_ADDR)==OTA_FLAG_MAGIC || unfinished)
	{
		(void)run_c3_upgrade();
		/* 失败响应可能还剩几个迟到字节，切回 AA55 救援解析器前先排空。 */
		if((SysTick->CTRL & SysTick_CTRL_ENABLE_Msk)!=0U)
			usart_discard_received_bytes(&update_usart);
	}
	else if(app_image_is_valid())
	{
		jump_to_app();		// App 完整有效就启动；无效则留在 Boot 等待救援升级
	}

	/* C3 本轮不可用或镜像不匹配时，关闭轮询时基，回到电脑直连救援协议。 */
	SysTick->CTRL=0U;
	usart_interrupt_init(&update_usart);
	/* 前面没有成功跳转时，Boot 会一直在这里接收本地救援帧。 */
	while(1)
	{
		if(rx_flag)
		{
			rx_flag=0;
			process_frame();
		}
	}
}

