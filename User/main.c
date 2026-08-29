#include "stm32f10x.h"                  // Device header
#include "flash.h"
#include "usart.h"

typedef void(*PFunc)(void);

static uint32_t total_len=0;
static uint32_t write_add=0;
static uint8_t  expected_seq=0;

void jump_to_app(void)
{
	uint32_t msp=*(volatile uint32_t*)(APP_ADDR+FW_HEADER_SIZE);
	if((msp & 0x2ffe0000)!=0x20000000)			//栈顶不在sram，app没有
		return;
	__disable_irq();
	__set_MSP(msp);		//APP 的栈顶
	PFunc reset=(PFunc)*(volatile uint32_t*)(APP_ADDR+FW_HEADER_SIZE+4);//app的Reset_Handler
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
						uint32_t fw_magic=*(volatile uint32_t*)APP_ADDR;		//现有的旧固件，不是要升级的固件
						uint32_t fw_version = *(volatile uint32_t*)(APP_ADDR+4);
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
	}else if((*(volatile uint32_t*)APP_ADDR)==FW_MAGIC)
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

