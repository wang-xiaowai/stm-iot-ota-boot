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
extern usart_t update_usart;
extern volatile data_format_t usart_data;

void usart_init(usart_t* usart);
void usart_interrupt_init(usart_t* x_urt);
void usart_send_string(usart_t* x_urt,const char* string);
void ACK(void);
void NACK(void);
void usart_send_frame(usart_t* x_urt,uint8_t cmd,const uint8_t* data,uint16_t len);

#endif
