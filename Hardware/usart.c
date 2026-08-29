#include "stm32f10x.h"
#include "usart.h"

#define DEBUG 0

volatile uint8_t rxbuf[RX_BUF_SIZE]={0};
volatile uint8_t rx_flag=0;
volatile uint16_t rx_len=0;
volatile uint8_t state=0;
volatile uint8_t rx_check=0;

//结构体封装																																						
usart_t update_usart={.usart=USART1, .port=GPIOA, .tx_pin=GPIO_Pin_9, .rx_pin=GPIO_Pin_10, .baudrate=115200};
volatile data_format_t usart_data={0};
void usart_init(usart_t* x_urt)
{
	RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOA,ENABLE);
	RCC_APB2PeriphClockCmd(RCC_APB2Periph_USART1,ENABLE);
	GPIO_InitTypeDef gpio;
	gpio.GPIO_Mode = GPIO_Mode_AF_PP;		//推挽输出，外设主动设置高低电平，驱动能力强
	gpio.GPIO_Pin = x_urt->tx_pin;
	gpio.GPIO_Speed = GPIO_Speed_50MHz;
	GPIO_Init(x_urt->port,&gpio);
	
	gpio.GPIO_Mode = GPIO_Mode_IN_FLOATING;
	gpio.GPIO_Pin = x_urt->rx_pin;			//输入配置速度没有意义
	
	GPIO_Init(x_urt->port,&gpio);
	
	USART_InitTypeDef usart_structinit;
	usart_structinit.USART_BaudRate = x_urt->baudrate;
	usart_structinit.USART_HardwareFlowControl = DISABLE;
	usart_structinit.USART_Mode = USART_Mode_Rx | USART_Mode_Tx;
	usart_structinit.USART_Parity = USART_Parity_No;
	usart_structinit.USART_StopBits = USART_StopBits_1;
	usart_structinit.USART_WordLength = USART_WordLength_8b;
	USART_Init(x_urt->usart,&usart_structinit);
	
	USART_Cmd(x_urt->usart,ENABLE);
}
//中断配置
void usart_interrupt_init(usart_t* x_urt)
{
	NVIC_InitTypeDef nvic_initstruct;
	if(x_urt->usart == USART1) nvic_initstruct.NVIC_IRQChannel = USART1_IRQn;
  else if(x_urt->usart == USART2) nvic_initstruct.NVIC_IRQChannel = USART2_IRQn;
	nvic_initstruct.NVIC_IRQChannelCmd=ENABLE;
	nvic_initstruct.NVIC_IRQChannelPreemptionPriority=0;
	nvic_initstruct.NVIC_IRQChannelSubPriority=0;
	NVIC_Init(&nvic_initstruct);
	
	USART_ITConfig(x_urt->usart,USART_IT_RXNE,ENABLE);			//配置接收中断
}

static void usart_send_char(usart_t* x_urt,uint8_t ch)
{
	while(!USART_GetFlagStatus(x_urt->usart,USART_FLAG_TXE));			//等发送寄存器空
	USART_SendData(x_urt->usart,ch);
}

void usart_send_string(usart_t* x_urt,const char* string)
{
	for(uint16_t i=0;string[i]!='\0';i++)
	{
		usart_send_char(x_urt,string[i]);
	}
	while(!USART_GetFlagStatus(x_urt->usart,USART_FLAG_TC));			//等待发送完成
}

void ACK(void)
{
	usart_send_char(&update_usart,0x06);
	while(!USART_GetFlagStatus(update_usart.usart,USART_FLAG_TC));			//等待发送完成
}

void NACK(void)
{
	usart_send_char(&update_usart,0x15);
}
#if(DEBUG)

void usart_send_frame(usart_t* x_urt,uint8_t cmd,const uint8_t* data,uint16_t len)
{
	uint8_t check=cmd^(len & 0xff)^(len>>8);
	usart_send_char(x_urt,0xAA);
	usart_send_char(x_urt,0x55);
	usart_send_char(x_urt,cmd);
	usart_send_char(x_urt,(len & 0xff));
	usart_send_char(x_urt,(len>>8));
	for(uint16_t i=0;i<len;i++)
	{
		check^=data[i];
		usart_send_char(x_urt,data[i]);
	}
	usart_send_char(x_urt,check);
}

#endif

void USART1_IRQHandler(void)
{
	if(USART_GetITStatus(update_usart.usart,USART_IT_RXNE))			//收到数据
	{
		uint8_t rxdata=(uint8_t)USART_ReceiveData(update_usart.usart);	//读DR同时清中断标志位
		switch(state)
		{
			case 0:
			{
				if(rxdata == DATA_MAGIC1) state=1;
				else state=0;
				break;
			}
			case 1:
			{
				if(rxdata == DATA_MAGIC2) state=2;
				else if(rxdata != 0xAA)state=0;
				break;
			}
			case 2:
			{
				usart_data.cmd=rxdata;
				rx_check=rxdata;
				state=3;
				break;
			}
			case 3:
			{
				usart_data.lenth=rxdata;
				rx_check^=rxdata;
				state=4;
				break;
			}
			case 4:
			{
				usart_data.lenth|=(rxdata<<8);
				rx_check^=rxdata;
				rx_len=0;	
				if(usart_data.lenth>RX_BUF_SIZE)
				{
					state=0;			//长度非法，重新收
				}else
				{
					state=5;
				}
				break;
			}
			case 5:
			{
				rxbuf[rx_len]=rxdata;
				rx_check^=rxdata;
				rx_len++;
				if(rx_len>=usart_data.lenth)
				{
					state=6;
				}
				break;
			}
			case 6:
			{
				if(rx_check==rxdata)
				{
					rx_flag=1;
				}
				state=0;
				break;
			}
		}
		if(rx_len>RX_BUF_SIZE)
		{
			rx_len=0;
		}
	}
}
