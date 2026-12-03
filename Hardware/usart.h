#ifndef USART_H_
#define USART_H_

#include "stm32f10x.h"
#include "stdint.h"
#include "string.h"

#define RX_BUF_SIZE 1024
#define DATA_MAGIC1 0xAA
#define DATA_MAGIC2 0x55

#define CMD_START 0x01
#define CMD_DATA  0x02
#define CMD_END   0x03

typedef struct {
	USART_TypeDef* usart;
	GPIO_TypeDef*  port;
	uint16_t		 tx_pin;
	uint16_t		 rx_pin;
	uint32_t   baudrate;
}usart_t;

typedef struct{
	uint8_t cmd;
	uint16_t lenth;
}data_format_t;

extern volatile uint8_t rxbuf[RX_BUF_SIZE];
extern volatile uint8_t rx_flag;
/* 本地救援口：目前连接电脑 COM4，继续兼容旧的 AA 55 帧升级协议。 */
extern usart_t update_usart;
/* C3 传输口：板载连接 USART2，PA2(TX)->IO6，PA3(RX)<-IO7。 */
extern usart_t c3_transport_usart;
extern volatile data_format_t usart_data;

void usart_init(usart_t* usart);
void usart_interrupt_init(usart_t* x_urt);
void usart_receive_interrupt_enable(usart_t* x_urt,FunctionalState enabled);
void usart_send_byte(usart_t* x_urt,uint8_t ch);
void usart_send_bytes(usart_t* x_urt,const uint8_t* data,uint16_t len);
void usart_send_string(usart_t* x_urt,const char* string);

/*
 * Boot 没有操作系统，下面用 SysTick 的 COUNTFLAG 做毫秒超时。
 * 它不打开 SysTick 中断，因此不会额外打断 Flash 写入，也不会影响 App 的时基。
 */
uint8_t usart_polling_timeout_init(void);
/* 用独立周期计数计算握手总耗时，避免逐字节超时反复重新计时。 */
uint32_t usart_timeout_start(void);
uint32_t usart_timeout_elapsed_ms(uint32_t start_cycles);
uint8_t usart_receive_byte_timeout(usart_t* x_urt,uint8_t* data,uint32_t timeout_ms);
void usart_discard_received_bytes(usart_t* x_urt);

void ACK(void);
void NACK(void);
void usart_send_frame(usart_t* x_urt,uint8_t cmd,const uint8_t* data,uint16_t len);

#endif
