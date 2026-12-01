#include "boot_image.h"
#include "flash.h"
#include "usart.h"

typedef void(*PFunc)(void);

/*
 * 固件头统一使用“小端”保存整数，例如 0x12345678 在 Flash 中依次为
 * 78 56 34 12。逐字节组合可避免 C 结构体对齐和编译器差异。
 */
static uint16_t flash_read_le16(uint32_t address)
{
	const volatile uint8_t *p=(const volatile uint8_t *)address;
	return (uint16_t)p[0] | ((uint16_t)p[1]<<8);
}

uint32_t flash_read_le32(uint32_t address)
{
	const volatile uint8_t *p=(const volatile uint8_t *)address;
	return (uint32_t)p[0] | ((uint32_t)p[1]<<8) |
		((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24);
}

uint8_t app_image_is_valid(void)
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
