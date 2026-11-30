/* 本地救援控制流的硬件桩：记录 ACK、NACK 和写入次数，模拟 Flash 内容。 */
#include "flash.h"
#include "ota_transaction.h"
#include "usart.h"

volatile uint8_t rxbuf[RX_BUF_SIZE];
volatile data_format_t usart_data;
static uint32_t ack_calls, nack_calls, write_calls, jump_calls, state_error;
static uint8_t fail_next_write;
/* PRODUCTION_GLOBALS */

void ACK(void) { ack_calls++; }
void NACK(void) { nack_calls++; }
static void send_start_nack(uint32_t version) { NACK(); }
static uint32_t flash_read_le32(uint32_t address) { return 0U; }
uint8_t ota_transaction_load_latest(ota_transaction_info_t *out) { return 0U; }
uint8_t ota_transaction_start(uint32_t version, uint32_t size, uint32_t crc) { return 1U; }
uint8_t ota_transaction_append_state(ota_transaction_state_t next) { return 1U; }
void flash_write_begin(void) { }
uint8_t flash_write_data(uint32_t address, const volatile uint8_t *data, uint32_t length)
{
    uint32_t index;
    write_calls++;
    if(fail_next_write) { fail_next_write=0U; return 0U; }
    for(index=0U;index<length;index++)
        *(volatile uint8_t *)(address+index)=data[index];
    return 1U;
}
uint32_t flash_calc_crc(uint32_t address, uint32_t length) { return 0U; }
static uint8_t app_image_is_valid(void) { return 1U; }
uint8_t flash_clear_flag(uint32_t address) { return 1U; }
void jump_to_app(void) { jump_calls++; }

/* PRODUCTION_FUNCTIONS */

static void send_data(uint8_t sequence, uint16_t length, uint8_t content)
{
    uint16_t index;
    usart_data.cmd=CMD_DATA;
    usart_data.lenth=length+1U;
    rxbuf[0]=sequence;
    for(index=0U;index<length && index<RX_BUF_SIZE-1U;index++)
        rxbuf[index+1U]=(uint8_t)(content+index);
    process_frame();
}

static void expect_progress(uint32_t bytes_written, uint8_t next_sequence)
{
    if(write_add!=APP_ADDR+bytes_written || expected_seq!=next_sequence)
        state_error=1U;
}

uint32_t test_entry(uint32_t scenario)
{
    uint16_t index;
    ack_calls=nack_calls=write_calls=jump_calls=state_error=0U;
    fail_next_write=0U;
    total_len=264U;
    write_add=APP_ADDR;
    expected_seq=0U;
    last_written_block_length=0U;
    if(scenario==1U) total_len=512U;
    if(scenario==16U) total_len=265U;

    /* 先接收首块；部分场景用于验证接收之前的拒绝行为。 */
    if(scenario!=7U && scenario!=8U && scenario!=9U && scenario!=10U
        && scenario!=11U && scenario!=17U)
        send_data(0U,256U,0x20U);

    switch(scenario)
    {
        case 0: /* 短尾块写满后丢 ACK，再发送同一块。 */
            send_data(1U,8U,0x40U); send_data(1U,8U,0x40U);
            expect_progress(264U,2U); break;
        case 1: /* 满长尾块重发。 */
            send_data(1U,256U,0x40U); send_data(1U,256U,0x40U);
            expect_progress(512U,2U); break;
        case 2: /* 剩余空间不足上一块长度，也应允许上一块重发。 */
            send_data(0U,256U,0x20U); expect_progress(256U,1U); break;
        case 3:
            send_data(1U,8U,0x40U); send_data(1U,8U,0x41U);
            expect_progress(264U,2U); break;
        case 4:
            send_data(1U,8U,0x40U); send_data(1U,7U,0x40U);
            expect_progress(264U,2U); break;
        case 5:
            send_data(1U,8U,0x40U); send_data(0U,256U,0x20U);
            expect_progress(264U,2U); break;
        case 6:
            send_data(2U,8U,0x40U); expect_progress(256U,1U); break;
        case 7:
            total_len=0U; write_add=0U; send_data(0U,8U,0x40U); break;
        case 8:
            send_data(0U,0U,0x40U); expect_progress(0U,0U); break;
        case 9:
            send_data(0U,RX_BUF_SIZE,0x40U); expect_progress(0U,0U); break;
        case 10:
            fail_next_write=1U; send_data(0U,256U,0x20U);
            expect_progress(0U,0U);
            send_data(0U,256U,0x20U); expect_progress(256U,1U); break;
        case 11: /* 8 位序号回绕后仍可识别上一块重发。 */
            total_len=512U; expected_seq=255U;
            send_data(255U,256U,0x20U); send_data(0U,256U,0x40U);
            send_data(0U,256U,0x40U); expect_progress(512U,1U); break;
        case 12: /* 新 START 清除上一轮的重发记录。 */
            usart_data.cmd=CMD_START; usart_data.lenth=8U;
            rxbuf[0]=8U; rxbuf[1]=1U; rxbuf[2]=rxbuf[3]=0U;
            rxbuf[4]=13U; rxbuf[5]=rxbuf[6]=rxbuf[7]=0U;
            process_frame();
            if(last_written_block_length!=0U) state_error=1U;
            send_data(0U,256U,0x80U); expect_progress(256U,1U); break;
        case 13:
            send_data(1U,8U,0x40U); send_data(2U,1U,0x50U);
            expect_progress(264U,2U); break;
        case 14:
            send_data(1U,8U,0x40U);
            for(index=0U;index<3U;index++) send_data(1U,8U,0x40U);
            expect_progress(264U,2U); break;
        case 15: /* 成功补 ACK 后仍能完成 END 流程。 */
            send_data(1U,8U,0x40U); send_data(1U,8U,0x40U);
            usart_data.cmd=CMD_END; usart_data.lenth=4U;
            rxbuf[0]=rxbuf[1]=rxbuf[2]=rxbuf[3]=0U;
            process_frame();
            if(jump_calls!=1U) state_error=1U;
            expect_progress(264U,2U); break;
        case 16:
            send_data(1U,9U,0x40U); send_data(1U,9U,0x40U);
            expect_progress(265U,2U); break;
        case 17: /* 尚未成功写任何块，序号 255 不能伪装成上一块。 */
            send_data(255U,8U,0x40U); expect_progress(0U,0U); break;
        case 18:
            *(volatile uint8_t *)(APP_ADDR+10U)=0U;
            send_data(0U,256U,0x20U); expect_progress(256U,1U); break;
    }
    return ack_calls | (nack_calls<<8) | (write_calls<<16) | (state_error<<24);
}
