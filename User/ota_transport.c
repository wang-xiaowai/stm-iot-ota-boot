#include "ota_transport.h"
#include "ota_transport_protocol.h"
#include <string.h>

#define OTA_TRANSPORT_LINE_BUFFER_SIZE 96U
#define OTA_TRANSPORT_COMMAND_BUFFER_SIZE 64U
#define OTA_TRANSPORT_MAX_NOISE_LINES 8U

/*
 * 计算一块二进制数据的 CRC-16/CCITT-FALSE，与 Python 模拟 C3 完全一致。
 * CRC16 只负责保护“一次串口传输的小数据块。
 * 如果不相等，只重传当前这个小块，不需要重新下载整个固件。
 */
static uint16_t transport_crc16(const uint8_t *data,uint16_t len)
{
	uint16_t crc=STMOTA_CRC16_INIT;
	uint16_t i;
	uint8_t bit;

	for(i=0U;i<len;i++)
	{
		/* 该算法不反射，所以本次输入字节先放到 CRC 的高 8 位。 */
		crc^=(uint16_t)data[i]<<8;
		for(bit=0U;bit<8U;bit++)
		{
			if((crc & 0x8000U)!=0U)
				crc=(uint16_t)((crc<<1)^STMOTA_CRC16_POLY);
			else
				crc=(uint16_t)(crc<<1);
		}
	}
	return crc;
}

/*
 * 解析esp回复命令
 * 从串口读取一行 ASCII 文本，行末必须是 CRLF。
 * 返回的 line 不包含 CRLF，并额外补 '\0'，方便后面的数字解析。
 */
static ota_transport_result_t transport_read_line(usart_t *port,
	char *line,uint16_t capacity)
{
	uint16_t used=0U;
	uint8_t byte;
	uint8_t saw_cr=0U;

	if(port==0 || line==0 || capacity<2U)
		return OTA_TRANSPORT_BAD_ARGUMENT;
	while(used<capacity-1U)
	{
		if(!usart_receive_byte_timeout(port,&byte,STMOTA_RESPONSE_TIMEOUT_MS))
			return OTA_TRANSPORT_TIMEOUT;
		if(saw_cr)
		{
			if(byte=='\n')
			{
				line[used]='\0';
				return OTA_TRANSPORT_OK;
			}
			/* 收到孤立的 '\r'，它也是正文的一部分，不能悄悄丢弃。 */
			line[used++]='\r';
			saw_cr=0U;
			if(used>=capacity-1U)
				break;
		}
		if(byte=='\r')
			saw_cr=1U;
		else
			line[used++]=(char)byte;
	}
	line[capacity-1U]='\0';
	return OTA_TRANSPORT_BAD_FORMAT;
}

/*
 * ESP-AT 的非静默串口会在正式响应前回显 AT 命令，并可能夹入空行和
 * "busy p..."。这些是 ESP-AT 外层噪声，不属于 STMOTA 业务协议。
 * 只允许跳过固定数量，避免线路持续收到垃圾时无限等待。
 */
static ota_transport_result_t transport_read_business_line(usart_t *port,
	char *line,uint16_t capacity)
{
	uint8_t skipped;
	ota_transport_result_t result;
	for(skipped=0U;skipped<OTA_TRANSPORT_MAX_NOISE_LINES;skipped++)
	{
		result=transport_read_line(port,line,capacity);
		if(result!=OTA_TRANSPORT_OK)
			return result;
		if(line[0]=='\0' || strncmp(line,"AT+",3U)==0
			|| strcmp(line,"busy p...")==0)
			continue;
		return OTA_TRANSPORT_OK;
	}
	return OTA_TRANSPORT_BAD_FORMAT;
}

/*
 * 它只检查数据后面是否确实跟着：\r\nOK\r\n
 */
static ota_transport_result_t transport_expect_bytes(usart_t *port,
	const uint8_t *expected,uint16_t len)
{
	uint16_t i;
	uint8_t byte;
	for(i=0U;i<len;i++)
	{
		if(!usart_receive_byte_timeout(port,&byte,STMOTA_RESPONSE_TIMEOUT_MS))
			return OTA_TRANSPORT_TIMEOUT;
		if(byte!=expected[i])
			return OTA_TRANSPORT_BAD_FORMAT;
	}
	return OTA_TRANSPORT_OK;
}

/* 把十进制 uint32 追加到命令缓冲区，不引入体积较大的 sprintf。 */
static uint8_t transport_append_u32_decimal(char *buffer,uint16_t capacity,
	uint16_t *used,uint32_t value)
{
	char reversed[10];
	uint8_t digits=0U;
	uint8_t i;

	do
	{
		reversed[digits++]=(char)('0'+value%10U);
		value/=10U;
	}while(value!=0U);
	if((uint32_t)*used+digits>=capacity)
		return 0U;
	for(i=0U;i<digits;i++)
		buffer[(*used)++]=reversed[digits-1U-i];
	return 1U;
}

static uint8_t transport_append_text(char *buffer,uint16_t capacity,
	uint16_t *used,const char *text)
{
	while(*text!='\0')
	{
		if((uint32_t)*used+1U>=capacity)
			return 0U;
		buffer[(*used)++]=*text++;
	}
	return 1U;
}

/* 生成 AT+STMOTAREAD=id,offset,length\r\n。 */
static uint8_t transport_build_read_command(char *command,uint16_t capacity,
	uint32_t request_id,uint32_t offset,uint16_t length,uint16_t *command_len)
{
	uint16_t used=0U;
	if(command==0 || command_len==0)
		return 0U;
	if(!transport_append_text(command,capacity,&used,STMOTA_READ_COMMAND_PREFIX)
		|| !transport_append_u32_decimal(command,capacity,&used,request_id)
		|| !transport_append_text(command,capacity,&used,",")
		|| !transport_append_u32_decimal(command,capacity,&used,offset)
		|| !transport_append_text(command,capacity,&used,",")
		|| !transport_append_u32_decimal(command,capacity,&used,length)
		|| !transport_append_text(command,capacity,&used,"\r\n"))
		return 0U;
	command[used]='\0';
	*command_len=used;
	return 1U;
}

static uint8_t transport_digit_value(char ch,uint8_t base,uint8_t *digit)
{
	if(ch>='0' && ch<='9')
		*digit=(uint8_t)(ch-'0');
	else if(base==16U && ch>='A' && ch<='F')
		*digit=(uint8_t)(ch-'A'+10);
	else if(base==16U && ch>='a' && ch<='f')
		*digit=(uint8_t)(ch-'a'+10);
	else
		return 0U;
	return *digit<base;
}

/*
 * 解析一个无符号整数，并要求后面紧跟 expected_end。
 * 用“先比较再乘”的方式防止恶意长数字造成 uint32 溢出。
 */
static uint8_t transport_parse_u32(const char **cursor,uint8_t base,
	char expected_end,uint32_t *value)
{
	const char *p;
	uint32_t result=0U;
	uint8_t digit;
	uint8_t has_digit=0U;

	if(cursor==0 || *cursor==0 || value==0)
		return 0U;
	p=*cursor;
	while(*p!=expected_end && *p!='\0')
	{
		if(!transport_digit_value(*p,base,&digit))
			return 0U;
		if(result>(0xFFFFFFFFUL-digit)/base)
			return 0U;
		result=result*base+digit;
		has_digit=1U;
		p++;
	}
	if(!has_digit || *p!=expected_end)
		return 0U;
	*value=result;
	*cursor=(expected_end=='\0') ? p : p+1;
	return 1U;
}

static uint8_t transport_line_starts_with(const char *line,const char *prefix,
	const char **fields)
{
	uint16_t prefix_len=(uint16_t)strlen(prefix);
	if(strncmp(line,prefix,prefix_len)!=0)
		return 0U;
	*fields=line+prefix_len;
	return 1U;
}

uint8_t ota_transport_begin(usart_t *port)
{
	if(port==0)
		return 0U;
	usart_init(port);
	/* 同一个 USART1 暂时复用时，中断解析器会抢走字节，所以主动拉取前必须关闭它。 */
	usart_receive_interrupt_enable(port,DISABLE);
	/* 排空函数本身也需要毫秒超时，所以必须先启动 SysTick 再调用它。 */
	if(!usart_polling_timeout_init())
		return 0U;
	usart_discard_received_bytes(port);
	return 1U;
}

ota_transport_result_t ota_transport_get_info(usart_t *port,
	ota_transport_info_t *info)
{
	char line[OTA_TRANSPORT_LINE_BUFFER_SIZE];
	const char *cursor;
	uint32_t protocol_version;
	uint32_t target_id;
	uint32_t chunk_size;
	ota_transport_result_t result;

	if(port==0 || info==0)
		return OTA_TRANSPORT_BAD_ARGUMENT;
	usart_discard_received_bytes(port);			//确保上一次esp已经应答完成
	usart_send_string(port,STMOTA_INFO_COMMAND);
	result=transport_read_business_line(port,line,sizeof(line));	//跳过回显/busy后解析响应
	if(result!=OTA_TRANSPORT_OK)
		return result;
	if(!transport_line_starts_with(line,STMOTA_INFO_RESPONSE_PREFIX,&cursor)
		|| !transport_parse_u32(&cursor,10U,',',&protocol_version)
		|| !transport_parse_u32(&cursor,16U,',',&target_id)
		|| !transport_parse_u32(&cursor,10U,',',&info->firmware_version)
		|| !transport_parse_u32(&cursor,10U,',',&info->total_size)
		|| !transport_parse_u32(&cursor,16U,',',&info->payload_crc32)
		|| !transport_parse_u32(&cursor,10U,'\0',&chunk_size))
		return OTA_TRANSPORT_BAD_FORMAT;

	/* INFO 后必须恰好再跟一行 OK，多余或缺失字符都不接受。 */
	result=transport_read_business_line(port,line,sizeof(line));
	if(result!=OTA_TRANSPORT_OK)
		return result;
	if(strcmp(line,"OK")!=0)
		return OTA_TRANSPORT_BAD_FORMAT;
	if(protocol_version!=STMOTA_PROTOCOL_VERSION
		|| target_id!=STMOTA_TARGET_ID)
		return OTA_TRANSPORT_MISMATCH;
	if(info->total_size<(OTA_IMAGE_HEADER_SIZE+8U)			//固件长度校验
		|| info->total_size>STMOTA_MAX_IMAGE_SIZE
		|| chunk_size==0U || chunk_size>STMOTA_MAX_CHUNK_SIZE)
		return OTA_TRANSPORT_BAD_FORMAT;
	info->chunk_size=(uint16_t)chunk_size;
	return OTA_TRANSPORT_OK;
}

ota_transport_result_t ota_transport_read_block(usart_t *port,
	uint32_t request_id,uint32_t offset,uint16_t length,uint8_t *buffer)
{
	char command[OTA_TRANSPORT_COMMAND_BUFFER_SIZE];
	char line[OTA_TRANSPORT_LINE_BUFFER_SIZE];
	const char *cursor;
	uint16_t command_len;
	uint16_t i;
	uint8_t byte;
	uint32_t response_id;
	uint32_t response_offset;
	uint32_t response_length;
	uint32_t response_crc;
	ota_transport_result_t result;
	static const uint8_t suffix[]="\r\nOK\r\n";

	if(port==0 || buffer==0 || length==0U || length>STMOTA_MAX_CHUNK_SIZE)
		return OTA_TRANSPORT_BAD_ARGUMENT;
	/* 使用减法式边界判断，避免 offset+length 在 uint32 上溢后绕回小数。 */
	if(offset>=STMOTA_MAX_IMAGE_SIZE || length>STMOTA_MAX_IMAGE_SIZE-offset)
		return OTA_TRANSPORT_BAD_ARGUMENT;
	if(!transport_build_read_command(command,sizeof(command),request_id,
		offset,length,&command_len))
		return OTA_TRANSPORT_BAD_ARGUMENT;

	usart_discard_received_bytes(port);
	usart_send_bytes(port,(const uint8_t *)command,command_len);
	result=transport_read_business_line(port,line,sizeof(line));
	if(result!=OTA_TRANSPORT_OK)
		return result;
	if(!transport_line_starts_with(line,STMOTA_DATA_RESPONSE_PREFIX,&cursor)
		|| !transport_parse_u32(&cursor,10U,',',&response_id)
		|| !transport_parse_u32(&cursor,10U,',',&response_offset)
		|| !transport_parse_u32(&cursor,10U,',',&response_length)
		|| !transport_parse_u32(&cursor,16U,'\0',&response_crc))
		return OTA_TRANSPORT_BAD_FORMAT;
	if(response_id!=request_id || response_offset!=offset			//id，偏移，长度判断
		|| response_length!=length)
		return OTA_TRANSPORT_MISMATCH;
	if(response_crc>0xFFFFU)				//crc校验
		return OTA_TRANSPORT_BAD_FORMAT;

	/* 从这里开始严格读取 length 个二进制字节，绝不在 payload 里搜索 CRLF 或 OK。 */
	for(i=0U;i<length;i++)
	{
		if(!usart_receive_byte_timeout(port,&byte,STMOTA_RESPONSE_TIMEOUT_MS))
			return OTA_TRANSPORT_TIMEOUT;
		buffer[i]=byte;
	}
	result=transport_expect_bytes(port,suffix,(uint16_t)(sizeof(suffix)-1U));			//两个crc对比判断
	if(result!=OTA_TRANSPORT_OK)
		return result;
	if(transport_crc16(buffer,length)!=(uint16_t)response_crc)
		return OTA_TRANSPORT_BAD_CRC;
	return OTA_TRANSPORT_OK;
}

const char *ota_transport_result_name(ota_transport_result_t result)
{
	switch(result)
	{
		case OTA_TRANSPORT_OK: return "OK";
		case OTA_TRANSPORT_TIMEOUT: return "TIMEOUT";
		case OTA_TRANSPORT_BAD_FORMAT: return "BAD_FORMAT";
		case OTA_TRANSPORT_MISMATCH: return "MISMATCH";
		case OTA_TRANSPORT_BAD_CRC: return "BAD_CRC";
		case OTA_TRANSPORT_BAD_ARGUMENT: return "BAD_ARGUMENT";
		default: return "UNKNOWN";
	}
}
