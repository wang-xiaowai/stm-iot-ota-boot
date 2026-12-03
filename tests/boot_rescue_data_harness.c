/* 本地救援控制流的硬件桩：记录 ACK、NACK 和写入次数，模拟 Flash 内容。 */
#include "flash.h"
#include "ota_transaction.h"
#include "usart.h"
#include "ota_progress_stm32.h"
const ota_progress_flash_t ota_progress_stm32={0};
static uint8_t c3_incomplete;
ota_progress_result_t ota_progress_load(const ota_progress_flash_t *io,ota_progress_info_t *out)
{
    out->state=OTA_PROGRESS_WRITING;
    return c3_incomplete?OTA_PROGRESS_OK:OTA_PROGRESS_EMPTY;
}

volatile uint8_t rxbuf[RX_BUF_SIZE];
volatile data_format_t usart_data;
static uint32_t ack_calls, nack_calls, write_calls, jump_calls, state_error;
static uint8_t fail_next_write;
static uint8_t transaction_start_ok, check_session_during_transaction;
static uint32_t installed_magic, installed_version, transaction_start_calls, flash_begin_calls;
static uint32_t saved_total_length, saved_write_address;
static uint8_t saved_expected_sequence;
static uint16_t saved_last_block_length;
static uint8_t has_end_transaction;
static ota_transaction_info_t end_transaction;
/* PRODUCTION_GLOBALS */

void ACK(void) { ack_calls++; }
void NACK(void) { nack_calls++; }
static void send_start_nack(uint32_t version) { NACK(); }
static uint32_t flash_read_le32(uint32_t address)
{
    if(address==APP_HEADER_ADDR+OTA_IMAGE_PAYLOAD_SIZE_OFFSET) return 8U;
    return address==APP_HEADER_ADDR ? installed_magic : installed_version;
}
uint8_t ota_transaction_load_latest(ota_transaction_info_t *out)
{
    if(has_end_transaction) *out=end_transaction;
    return has_end_transaction;
}
uint8_t ota_transaction_start(uint32_t version, uint32_t size, uint32_t crc)
{
    transaction_start_calls++;
    /* 建立事务时，新 START 仍不能提前修改当前会话。 */
    if(check_session_during_transaction
        && (total_len!=saved_total_length || write_add!=saved_write_address
            || expected_seq!=saved_expected_sequence
            || last_written_block_length!=saved_last_block_length))
        state_error=1U;
    return transaction_start_ok;
}
uint8_t ota_transaction_append_state(ota_transaction_state_t next) { return 1U; }
void flash_write_begin(void) { flash_begin_calls++; }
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
    iap_upgrade_process_frame();
}

static void expect_progress(uint32_t bytes_written, uint8_t next_sequence)
{
    if(write_add!=APP_ADDR+bytes_written || expected_seq!=next_sequence)
        state_error=1U;
}

static void save_session(void)
{
    saved_total_length=total_len;
    saved_write_address=write_add;
    saved_expected_sequence=expected_seq;
    saved_last_block_length=last_written_block_length;
}

static void expect_saved_session(void)
{
    if(total_len!=saved_total_length || write_add!=saved_write_address
        || expected_seq!=saved_expected_sequence
        || last_written_block_length!=saved_last_block_length)
        state_error=1U;
}

static void send_start(uint32_t package_length, uint32_t version, uint16_t frame_length)
{
    uint8_t index;
    usart_data.cmd=CMD_START;
    usart_data.lenth=frame_length;
    for(index=0U;index<4U;index++)
    {
        rxbuf[index]=(uint8_t)(package_length>>(index*8U));
        rxbuf[index+4U]=(uint8_t)(version>>(index*8U));
    }
    iap_upgrade_process_frame();
}

uint32_t test_entry(uint32_t scenario)
{
    uint16_t index;
    ack_calls=nack_calls=write_calls=jump_calls=state_error=0U;
    fail_next_write=0U;
    c3_incomplete=0U;
    transaction_start_ok=1U;
    has_end_transaction=0U;
    check_session_during_transaction=0U;
    installed_magic=installed_version=transaction_start_calls=flash_begin_calls=0U;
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

    /* START 回归先保存已写首块的会话，便于验证拒绝后重发和继续下载。 */
    if(scenario>=19U)
    {
        save_session();
        check_session_during_transaction=1U;
    }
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
            iap_upgrade_process_frame();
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
            has_end_transaction=1U;
            end_transaction.state=OTA_TRANSACTION_STATE_WRITING;
            end_transaction.firmware_version=installed_version=12U;
            end_transaction.total_size=264U;
            usart_data.cmd=CMD_END; usart_data.lenth=4U;
            rxbuf[0]=rxbuf[1]=rxbuf[2]=rxbuf[3]=0U;
            iap_upgrade_process_frame();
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
        case 19: /* START 帧长度不合法。 */
            send_start(512U,13U,7U); break;
        case 20: /* 包总长低于最小值。 */
            send_start(263U,13U,8U); break;
        case 21: /* 包总长超过 App 区。 */
            send_start(APP_ADDR_END-APP_ADDR+1U,13U,8U); break;
        case 22: /* 同版本被拒绝。 */
            installed_magic=FW_MAGIC; installed_version=12U;
            send_start(512U,12U,8U); break;
        case 23: /* 低版本被拒绝。 */
            installed_magic=FW_MAGIC; installed_version=12U;
            send_start(512U,11U,8U); break;
        case 24: /* 建立事务失败。 */
            transaction_start_ok=0U;
            send_start(512U,13U,8U); break;
        case 25: /* 成功后才一起更新总长、写指针、序号和上一块记录。 */
            send_start(512U,13U,8U);
            if(total_len!=512U || last_written_block_length!=0U
                || transaction_start_calls!=1U || flash_begin_calls!=1U)
                state_error=1U;
            expect_progress(0U,0U);
            send_data(0U,256U,0x80U); expect_progress(256U,1U); break;
        case 26: /* 拒绝 START 后仍能重发旧块和接收旧会话尾块。 */
            send_start(263U,13U,8U);
            expect_saved_session();
            send_data(0U,256U,0x20U);
            send_data(1U,8U,0x40U);
            expect_progress(264U,2U);
            if(total_len!=264U || transaction_start_calls!=0U || flash_begin_calls!=0U)
                state_error=1U;
            break;
        case 27: /* C3 第 0 页已写入新版本但未 VALID，IAP 同版本仍可接管。 */
            c3_incomplete=1U;installed_magic=FW_MAGIC;installed_version=12U;
            send_start(512U,12U,8U);
            if(total_len!=512U || last_written_block_length!=0U || transaction_start_calls!=1U)
                state_error=1U;
            send_data(0U,256U,0x80U);expect_progress(256U,1U);break;
    }
    if(scenario>=19U && scenario<=24U)
    {
        expect_saved_session();
        if(flash_begin_calls!=0U || transaction_start_calls!=(scenario==24U ? 1U : 0U))
            state_error=1U;
    }
    return ack_calls | (nack_calls<<8) | (write_calls<<16) | (state_error<<24);
}
