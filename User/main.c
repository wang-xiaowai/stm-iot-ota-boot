#include "stm32f10x.h"                  // Device header
#include "flash.h"
#include "usart.h"

typedef void(*PFunc)(void);

static uint32_t total_len=0;
static uint32_t write_add=0;
static uint8_t  expected_seq=0;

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

	if(flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_MAGIC_OFFSET)!=OTA_IMAGE_MAGIC)
		return 0;
	if(flash_read_le16(APP_HEADER_ADDR+OTA_IMAGE_HEADER_VERSION_OFFSET)!=OTA_IMAGE_HEADER_VERSION)
		return 0;
	if(flash_read_le16(APP_HEADER_ADDR+OTA_IMAGE_HEADER_SIZE_OFFSET)!=OTA_IMAGE_HEADER_SIZE)
		return 0;
	if(flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_TARGET_ID_OFFSET)!=OTA_IMAGE_TARGET_ID)
		return 0;
	if(flash_calc_crc(APP_HEADER_ADDR,OTA_IMAGE_HEADER_CRC32_OFFSET)!=
		flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_HEADER_CRC32_OFFSET))
		return 0;

	payload_size=flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_PAYLOAD_SIZE_OFFSET);
	if(payload_size<8 || payload_size>OTA_IMAGE_MAX_PAYLOAD_SIZE)
		return 0;
	payload_end=APP_VECTOR_ADDR+payload_size;
	if(payload_end<APP_VECTOR_ADDR || payload_end>APP_ADDR_END)
		return 0;
	if(flash_calc_crc(APP_VECTOR_ADDR,payload_size)!=
		flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_PAYLOAD_CRC32_OFFSET))
		return 0;

	msp=flash_read_le32(APP_VECTOR_ADDR);
	if(msp<0x20000000UL || msp>0x20005000UL || (msp & 7U)!=0)
		return 0;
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
	SCB->VTOR=APP_VECTOR_ADDR;
	__set_MSP(msp);
	/* Cortex-M 复位默认 PRIMASK=0，App 启动代码也按这个前提运行。 */
	__enable_irq();
	reset();
}

void process_frame(void)
{
    switch(usart_data.cmd)
    {																								 //[LEN_L][LEN_H]
        case CMD_START:			//开始帧[AA][55][CMD_START][0x40][0x00][total_len低8位][次低8位][次高8位][高8位][version][CHK]
				{
						expected_seq=0;
            total_len = (uint32_t)rxbuf[0] | (uint32_t)rxbuf[1]<<8 | (uint32_t)rxbuf[2]<<16 | (uint32_t)rxbuf[3]<<24;
						uint32_t update_ver = (uint32_t)rxbuf[4] | (uint32_t)rxbuf[5]<<8 | (uint32_t)rxbuf[6]<<16 | (uint32_t)rxbuf[7]<<24;
            if(total_len==0 || total_len>(APP_ADDR_END-APP_ADDR)) { NACK(); break; }
						uint32_t fw_magic=flash_read_le32(APP_HEADER_ADDR);		//现有的旧固件，不是要升级的固件
						uint32_t fw_version=flash_read_le32(APP_HEADER_ADDR+OTA_IMAGE_FW_VERSION_OFFSET);
						if(fw_magic==FW_MAGIC && update_ver<=fw_version)		//现有旧固件合法且新版本才更新
						{
							NACK();
							break;
						}
            write_add = APP_ADDR;
            flash_write_begin();
            ACK();
            break;
				}
        case CMD_DATA:			//数据帧[AA][55][CMD_DATA][LEN_L][LEN_H][seq][data...][CHK],第一帧seq后带固件魔数跟版本号
				{
						if(expected_seq==rxbuf[0])		//序号正确
						{
							flash_write_data(write_add, rxbuf+1, usart_data.lenth-1);
							write_add += usart_data.lenth-1;
							expected_seq++;
							ACK();
						}else if(expected_seq>rxbuf[0])			//序号小了，已经收过了
						{
							ACK();
						}else			//序号大了，丢包
						{
							NACK();
						}
            break;
				}																					//[LEN_L][LEN_H]
        case CMD_END:			 //结束帧[AA][55][CMD_END][0x40][0x00][crc低8位][次低8位][次高8位][高8位][CHK]
				{
						uint32_t rx_crc=(uint32_t)rxbuf[0] | (uint32_t)rxbuf[1]<<8 | (uint32_t)rxbuf[2]<<16| (uint32_t)rxbuf[3]<<24;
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
	usart_init(&update_usart);
	usart_interrupt_init(&update_usart);
	
	if((*(volatile uint32_t*)OTA_FLAG_ADDR)==OTA_FLAG_MAGIC)		//升级标志位
	{
		if(rx_flag)
		{
			rx_flag=0;
			process_frame();
		}
	}else if(app_image_is_valid())
	{
		jump_to_app();		// 有有效 app 就跳走；无效(MSP 校验不过)则返回，继续等升级
	}
	while(1)
	{
		if(rx_flag)
		{
			rx_flag=0;
			process_frame();
		}
	}
}

