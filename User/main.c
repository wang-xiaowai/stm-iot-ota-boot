#include "stm32f10x.h"                  // Device header
#include "flash.h"
#include "usart.h"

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
					/* 新一轮升级从第 0 个数据块开始。 */
					expected_seq=0;
            total_len = (uint32_t)rxbuf[0] | (uint32_t)rxbuf[1]<<8 | (uint32_t)rxbuf[2]<<16 | (uint32_t)rxbuf[3]<<24;
						uint32_t update_ver = (uint32_t)rxbuf[4] | (uint32_t)rxbuf[5]<<8 | (uint32_t)rxbuf[6]<<16 | (uint32_t)rxbuf[7]<<24;
					/* 固件包不能为空，也不能超过 0x08004000~0x08010000 的 App 区。 */
            if(total_len==0 || total_len>(APP_ADDR_END-APP_ADDR)) { NACK(); break; }
						uint32_t fw_magic=flash_read_le32(APP_HEADER_ADDR);		//现有的旧固件，不是要升级的固件
						uint32_t fw_version=flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_FW_VERSION_OFFSET);
						/* 已存在固件时只允许版本号变大，避免误刷旧版本。 */
						if(fw_magic==FW_MAGIC && update_ver<=fw_version)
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
						if(expected_seq==rxbuf[0])		// 序号正确：写入本块并等待下一序号
						{
							flash_write_data(write_add, rxbuf+1, usart_data.lenth-1);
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
						uint32_t rx_crc=(uint32_t)rxbuf[0] | (uint32_t)rxbuf[1]<<8 | (uint32_t)rxbuf[2]<<16| (uint32_t)rxbuf[3]<<24;
						/* 长度、接收字节数和整包 CRC 三项都正确，升级才算成功。 */
						if(write_add == APP_ADDR + total_len && usart_data.lenth==4
							&& flash_calc_crc(APP_ADDR,total_len)==rx_crc) 
						{ 
							ACK();
							flash_clear_flag(OTA_FLAG_ADDR);
							jump_to_app(); 
						}
            else NACK();
            break;
				}
    }
}

int main()
{
	/* 目前的电脑直连验证使用 USART1：PA9(TX)、PA10(RX)、115200。 */
	usart_init(&update_usart);
	usart_interrupt_init(&update_usart);
	
	/* 升级标志存在时优先留在 Boot，等待发送端下发新固件。 */
	if((*(volatile uint32_t*)OTA_FLAG_ADDR)==OTA_FLAG_MAGIC)
	{
		if(rx_flag)
		{
			rx_flag=0;
			process_frame();
		}
	}else if(app_image_is_valid())
	{
		jump_to_app();		// App 完整有效就启动；无效则留在 Boot 等待救援升级
	}
	/* 前面没有成功跳转时，Boot 会一直在这里接收升级帧。 */
	while(1)
	{
		if(rx_flag)
		{
			rx_flag=0;
			process_frame();
		}
	}
}

