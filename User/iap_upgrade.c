#include "iap_upgrade.h"
#include "boot_image.h"
#include "flash.h"
#include "usart.h"
#include "ota_transaction.h"
#include "ota_progress_stm32.h"

/*
 * 下面 3 个变量只在一次升级过程中使用：
 * total_len   ：PC 将要发送的完整固件包长度（包含 256 字节固件头）。
 * write_add   ：下一批数据应写入 STM32 Flash 的地址。
 * expected_seq：下一帧应该携带的序号，用来识别丢包和重复包。
 */
static uint32_t total_len=0;
static uint32_t write_add=0;
static uint8_t  expected_seq=0;
/* 只记录上一块成功写入的长度；重发内容直接与 Flash 比较，不另占数据缓冲区。 */
static uint16_t last_written_block_length=0U;

/* START 失败固定返回 NACK 加当前 App 版本，供 PC 输出明确的版本诊断。 */
static void send_start_nack(uint32_t current_version)
{
	uint8_t response[5];

	response[0]=0x15U;
	response[1]=(uint8_t)(current_version & 0xFFU);
	response[2]=(uint8_t)((current_version>>8) & 0xFFU);
	response[3]=(uint8_t)((current_version>>16) & 0xFFU);
	response[4]=(uint8_t)((current_version>>24) & 0xFFU);
	usart_send_bytes(&update_usart,response,(uint16_t)sizeof(response));
}

/* 停等协议只允许重发上一块；必须先识别重发，再检查新数据的剩余空间。 */
static void process_rescue_data(void)
{
	uint16_t payload_length;
	uint16_t index;
	uint32_t previous_block_address;

	if(usart_data.lenth<2U || usart_data.lenth>RX_BUF_SIZE
		|| total_len<(OTA_IMAGE_HEADER_SIZE+8U)
		|| total_len>APP_ADDR_END-APP_ADDR
		|| write_add<APP_ADDR || write_add>APP_ADDR+total_len)
	{
		NACK();
		return;
	}
	payload_length=usart_data.lenth-1U;

	/* 即使整包已写满，上一块的 ACK 丢失后仍须允许同一块重发。 */
	if(last_written_block_length!=0U
		&& rxbuf[0]==(uint8_t)(expected_seq-1U))
	{
		if(payload_length!=last_written_block_length
			|| last_written_block_length>write_add-APP_ADDR)
		{
			NACK();
			return;
		}
		previous_block_address=write_add-last_written_block_length;
		/* 序号相同还不够：长度与已写入内容也必须完全一致，才能补回 ACK。 */
		for(index=0U;index<payload_length;index++)
		{
			if(*(const volatile uint8_t *)(previous_block_address+index)!=rxbuf[index+1U])
			{
				NACK();
				return;
			}
		}
		ACK();
		return;
	}

	/* 新数据必须是期望序号且不越界；更早的旧块和超前块一律拒绝。 */
	if(rxbuf[0]!=expected_seq || payload_length>APP_ADDR+total_len-write_add)
	{
		NACK();
		return;
	}
	if(!flash_write_data(write_add,rxbuf+1,payload_length))
	{
		NACK();
		return;
	}
	last_written_block_length=payload_length;
	write_add+=payload_length;
	expected_seq++;
	ACK();
}

/* END 必须对应已接受的 START；重试时从最新事务状态继续，不能重复追加同一状态。 */
static void process_rescue_end(void)
{
	ota_transaction_info_t transaction;
	uint32_t received_package_crc;

	if(usart_data.lenth!=4U || total_len<(OTA_IMAGE_HEADER_SIZE+8U)
		|| total_len>APP_ADDR_END-APP_ADDR || write_add!=APP_ADDR+total_len)
	{
		NACK();
		return;
	}
	/* 事务中的版本和总长来自成功接受的 START，不能只相信实际包头。 */
	if(!ota_transaction_load_latest(&transaction)
		|| transaction.total_size!=total_len
		|| flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_FW_VERSION_OFFSET)
			!=transaction.firmware_version
		|| flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_PAYLOAD_SIZE_OFFSET)
			!=total_len-OTA_IMAGE_HEADER_SIZE)
	{
		NACK();
		return;
	}

	if(transaction.state==OTA_TRANSACTION_STATE_WRITING)
	{
		if(!ota_transaction_append_state(OTA_TRANSACTION_STATE_VERIFYING))
		{
			NACK();
			return;
		}
		transaction.state=OTA_TRANSACTION_STATE_VERIFYING;
	}
	else if(transaction.state!=OTA_TRANSACTION_STATE_VERIFYING
		&& transaction.state!=OTA_TRANSACTION_STATE_VALID)
	{
		NACK();
		return;
	}

	received_package_crc=(uint32_t)rxbuf[0] | (uint32_t)rxbuf[1]<<8
		| (uint32_t)rxbuf[2]<<16 | (uint32_t)rxbuf[3]<<24;
	/* 每次重试都重新核对整包 CRC、包头和 App，VALID 也不能绕过镜像校验。 */
	if(flash_calc_crc(APP_ADDR,total_len)!=received_package_crc || !app_image_is_valid())
	{
		NACK();
		return;
	}
	/* VERIFYING 可重新校验并提交；VALID 只做收尾，避免重复提交被状态机拒绝。 */
	if(transaction.state==OTA_TRANSACTION_STATE_VERIFYING
		&& !ota_transaction_append_state(OTA_TRANSACTION_STATE_VALID))
	{
		NACK();
		return;
	}
	if(!flash_clear_flag(OTA_FLAG_ADDR))
	{
		NACK();
		return;
	}
	ACK();
	jump_to_app();
}

static void iap_upgrade_process_frame(void)
{
	/*
	 * 升级协议分 3 步：START 告知总长 -> DATA 分块写入 -> END 做整包校验。
	 * 每一帧处理完都会回复 ACK(0x06) 或 NACK(0x15)；START NACK 还会附带当前版本。
	 */
    switch(usart_data.cmd)
    {																								 //[LEN_L][LEN_H]
		/* START 的 DATA 长度固定为 8：4 字节总长度 + 4 字节版本号。 */
		case CMD_START:			// [AA][55][CMD_START][0x08][0x00][total_len(4B)][version(4B)][CHK]
				{
					uint32_t requested_firmware_version;
					uint32_t requested_total_length;
					uint32_t fw_magic;
					uint32_t fw_version;
					ota_transaction_info_t rescue_transaction;
					ota_progress_info_t c3_progress;
					uint8_t rescue_is_recovery;
					fw_magic=flash_read_le32(APP_HEADER_ADDR);
					fw_version=(fw_magic==FW_MAGIC)
						? flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_FW_VERSION_OFFSET)
						: 0xFFFFFFFFUL;
					if(usart_data.lenth!=8U)
					{
						send_start_nack(fw_version);
						break;
					}
					/* 先解析到临时变量，拒绝新请求时保留原会话及上一块重发记录。 */
					requested_total_length=(uint32_t)rxbuf[0] | (uint32_t)rxbuf[1]<<8
						| (uint32_t)rxbuf[2]<<16 | (uint32_t)rxbuf[3]<<24;
					requested_firmware_version=(uint32_t)rxbuf[4] | (uint32_t)rxbuf[5]<<8
						| (uint32_t)rxbuf[6]<<16 | (uint32_t)rxbuf[7]<<24;
					/* 固件包不能为空，也不能超过 0x08004000~0x08010000 的 App 区。 */
					if(requested_total_length<(OTA_IMAGE_HEADER_SIZE+8U)
						|| requested_total_length>(APP_ADDR_END-APP_ADDR))
					{
						send_start_nack(fw_version);
						break;
					}
					rescue_is_recovery=ota_transaction_load_latest(&rescue_transaction)
						&& ota_transaction_is_unfinished(&rescue_transaction);
					/* 只读取 C3 危险状态；接受 START 后由 IAP 独占并重建事务页。 */
					if(ota_progress_load(&ota_progress_stm32,&c3_progress)==OTA_PROGRESS_OK
						&& c3_progress.state!=OTA_PROGRESS_VALID)
						rescue_is_recovery=1U;
					/*
					 * 正常情况下只允许版本号变大。若上次升级中途断电，则必须允许电脑
					 * 重新发送同版本，否则新包头已经写入后会把唯一的救援通路堵死。
					 */
						if(!rescue_is_recovery && fw_magic==FW_MAGIC
							&& requested_firmware_version<=fw_version)
						{
							send_start_nack(fw_version);
							break;
						}
					/*
					 * 旧救援协议的 START 没带 payload CRC，只能暂存 0；但 WRITING 仍必须
					 * 在擦 App 前提交，从而保证救援升级中途断电时 Boot 不会跳残缺 App。
					 */
					if(!ota_transaction_start(requested_firmware_version,requested_total_length,0U))
					{
						send_start_nack(fw_version);
						break;
					}
					/* 校验通过且 WRITING 提交成功后，再一起切换到新会话。 */
					total_len=requested_total_length;
					write_add=APP_ADDR;
					expected_seq=0U;
					last_written_block_length=0U;
					flash_write_begin();
					ACK();
					break;
				}
		/* 固件头已经是整包开头，所以第 0 个 DATA 块自然会先写入 magic、版本等字段。 */
		case CMD_DATA: // [AA][55][CMD_DATA][LEN_L][LEN_H][seq][固件数据...][CHK]
			process_rescue_data();
			break;
		/* END 的 DATA 长度固定为 4，只携带完整固件包的 CRC32。 */
		case CMD_END: // [AA][55][CMD_END][0x04][0x00][crc32(4B)][CHK]
			process_rescue_end();
			break;
    }
}

/* C3 失败后由主流程调用本入口；只初始化和消费本地救援通道。 */
void iap_upgrade_run(void)
{
	usart_init(&update_usart);
	usart_receive_interrupt_enable(&update_usart,DISABLE);
	if((SysTick->CTRL & SysTick_CTRL_ENABLE_Msk)!=0U)
		usart_discard_received_bytes(&update_usart);
	SysTick->CTRL=0U;
	usart_interrupt_init(&update_usart);
	while(1)
	{
		if(rx_flag)
		{
			rx_flag=0U;
			iap_upgrade_process_frame();
		}
	}
}
