#include "stm32f10x.h"
#include "usart.h"

#define DEBUG 0

volatile uint8_t rxbuf[RX_BUF_SIZE]={0};
volatile uint8_t rx_flag=0;
volatile uint16_t rx_len=0;
volatile uint8_t state=0;
volatile uint8_t rx_check=0;

/*
 * 两个名字代表两个“用途”，不是说现在已经用了两组物理串口：
 * update_usart       是电脑直连的本地救援口；
 * c3_transport_usart 是 Boot 主动拉取固件的 C3 通道。
 *
 * ESP32-C3 已按硬件原理图连接 USART2：PA2(TX)->ESP IO6(RX)，
 * PA3(RX)<-ESP IO7(TX)。USART1 继续留给电脑 COM4 本地救援。
 */
usart_t update_usart={.usart=USART1, .port=GPIOA, .tx_pin=GPIO_Pin_9, .rx_pin=GPIO_Pin_10, .baudrate=115200};
usart_t c3_transport_usart={.usart=USART2, .port=GPIOA, .tx_pin=GPIO_Pin_2, .rx_pin=GPIO_Pin_3, .baudrate=115200};
volatile data_format_t usart_data={0};
void usart_init(usart_t* x_urt)
{
	uint32_t gpio_clock;

	/* 当前板子只计划使用 GPIOA 上的 USART1/USART2，遇到其他配置就拒绝初始化。 */
	if(x_urt==0 || x_urt->port!=GPIOA)
		return;
	gpio_clock=RCC_APB2Periph_GPIOA;
	RCC_APB2PeriphClockCmd(gpio_clock,ENABLE);
	if(x_urt->usart==USART1)
		RCC_APB2PeriphClockCmd(RCC_APB2Periph_USART1,ENABLE);
	else if(x_urt->usart==USART2)
		RCC_APB1PeriphClockCmd(RCC_APB1Periph_USART2,ENABLE);
	else
		return;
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
	if(x_urt==0)
		return;
	if(x_urt->usart == USART1) nvic_initstruct.NVIC_IRQChannel = USART1_IRQn;
  else if(x_urt->usart == USART2) nvic_initstruct.NVIC_IRQChannel = USART2_IRQn;
	else return;
	nvic_initstruct.NVIC_IRQChannelCmd=ENABLE;
	nvic_initstruct.NVIC_IRQChannelPreemptionPriority=0;
	nvic_initstruct.NVIC_IRQChannelSubPriority=0;
	NVIC_Init(&nvic_initstruct);
	
	USART_ITConfig(x_urt->usart,USART_IT_RXNE,ENABLE);			//配置接收中断
}

void usart_receive_interrupt_enable(usart_t* x_urt,FunctionalState enabled)
{
	if(x_urt!=0)
		USART_ITConfig(x_urt->usart,USART_IT_RXNE,enabled);
}

void usart_send_byte(usart_t* x_urt,uint8_t ch)
{
	while(!USART_GetFlagStatus(x_urt->usart,USART_FLAG_TXE));			//等发送寄存器空
	USART_SendData(x_urt->usart,ch);
}

void usart_send_bytes(usart_t* x_urt,const uint8_t* data,uint16_t len)
{
	uint16_t i;
	if(x_urt==0 || data==0)
		return;
	for(i=0U;i<len;i++)
		usart_send_byte(x_urt,data[i]);
	/* TC 表示最后一个停止位也已经发完，而不仅仅是发送寄存器空。 */
	while(!USART_GetFlagStatus(x_urt->usart,USART_FLAG_TC));
}

void usart_send_string(usart_t* x_urt,const char* string)
{
	for(uint16_t i=0;string[i]!='\0';i++)
	{
		usart_send_byte(x_urt,string[i]);
	}
	while(!USART_GetFlagStatus(x_urt->usart,USART_FLAG_TC));			//等待发送完成
}

uint8_t usart_polling_timeout_init(void)
{
	/* LOAD 只有 24 位；正常 72MHz 系统时钟的 1ms 重装值为 71999。 */
	uint32_t ticks=SystemCoreClock/1000U;
	if(ticks==0U || ticks>SysTick_LOAD_RELOAD_Msk)
		return 0U;
	SysTick->LOAD=ticks-1U;
	SysTick->VAL=0U;
	/* 故意不设置 TICKINT：只轮询 COUNTFLAG，不进入 SysTick_Handler。 */
	SysTick->CTRL=SysTick_CTRL_CLKSOURCE_Msk | SysTick_CTRL_ENABLE_Msk;
	/* Cortex-M3 的周期计数器独立于读取即清零的 COUNTFLAG。 */
	CoreDebug->DEMCR|=CoreDebug_DEMCR_TRCENA_Msk;
	*(volatile uint32_t *)0xE0001000UL|=1U;
	return 1U;
}

uint32_t usart_timeout_start(void)
{
	return *(const volatile uint32_t *)0xE0001004UL;
}

uint32_t usart_timeout_elapsed_ms(uint32_t start_cycles)
{
	uint32_t cycles_per_ms=SystemCoreClock/1000U;
	if(cycles_per_ms==0U)return 0xFFFFFFFFUL;
	/* 先做无符号周期差，再换算毫秒；20秒预算小于72MHz下的一次回绕。 */
	return (usart_timeout_start()-start_cycles)/cycles_per_ms;
}

uint8_t usart_receive_byte_timeout(usart_t* x_urt,uint8_t* data,uint32_t timeout_ms)
{
	uint32_t elapsed_ms=0U;
	if(x_urt==0 || data==0 || timeout_ms==0U)
		return 0U;

	while(elapsed_ms<timeout_ms)
	{
		if(USART_GetFlagStatus(x_urt->usart,USART_FLAG_RXNE)!=RESET)
		{
			*data=(uint8_t)USART_ReceiveData(x_urt->usart);
			return 1U;
		}
		/* COUNTFLAG 每经过一个 SysTick 周期置 1，读取 CTRL 后自动清零。 */
		if((SysTick->CTRL & SysTick_CTRL_COUNTFLAG_Msk)!=0U)
			elapsed_ms++;
	}
	return 0U;
}

void usart_discard_received_bytes(usart_t* x_urt)
{
	uint8_t discarded;
	if(x_urt==0)
		return;
	/*
	 * 发送新命令前清掉迟到的旧响应，避免把上一次应答错配给本次请求。
	 * 不能只看一眼 RXNE：115200 波特率下相邻字节之间仍有短暂空隙，若此时退出，
	 * 旧响应的后半段会在新命令发出后继续到达。这里一直丢弃，直到连续 20ms 无字节。
	 */
	while(usart_receive_byte_timeout(x_urt,&discarded,20U))
	{
		/* 只为排空串口，字节内容无需处理。 */
	}
}

void ACK(void)
{
	usart_send_byte(&update_usart,0x06);
	while(!USART_GetFlagStatus(update_usart.usart,USART_FLAG_TC));			//等待发送完成
}

void NACK(void)
{
	usart_send_byte(&update_usart,0x15);
}
#if(DEBUG)

void usart_send_frame(usart_t* x_urt,uint8_t cmd,const uint8_t* data,uint16_t len)
{
	uint8_t check=cmd^(len & 0xff)^(len>>8);
	usart_send_byte(x_urt,0xAA);
	usart_send_byte(x_urt,0x55);
	usart_send_byte(x_urt,cmd);
	usart_send_byte(x_urt,(len & 0xff));
	usart_send_byte(x_urt,(len>>8));
	for(uint16_t i=0;i<len;i++)
	{
		check^=data[i];
		usart_send_byte(x_urt,data[i]);
	}
	usart_send_byte(x_urt,check);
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
