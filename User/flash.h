#ifndef _FLASH_H_
#define _FLASH_H_

#include "stm32f10x.h"                  // Device header

#define APP_ADDR 			0x08004000
#define APP_ADDR_END	0x08010000			//64kbflash

#define OTA_FLAG_ADDR 			0x08003C00	
#define OTA_FLAG_ADDR_END 	0x08004000	
#define OTA_FLAG_MAGIC  		0xA5A5A5A5

//firmware(¹Ì¼þ)²ÎÊý
#define FW_MAGIC 			 0x4A4C4657
#define FW_HEADER_SIZE 0x100

#define PAGE_SIZE	0x400

void flash_write_data(uint32_t add,const volatile uint8_t* data,uint32_t len);
void flash_write_begin(void);
void flash_clear_flag(uint32_t add);
uint32_t flash_calc_crc(uint32_t add,uint32_t len);

#endif
