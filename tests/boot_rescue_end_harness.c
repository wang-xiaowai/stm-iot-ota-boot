/* END 回归使用真实包头、向量表、CRC 和 App 校验，仅模拟事务与应答硬件。 */
#include "flash.h"
#include "ota_transaction.h"
#include "usart.h"

volatile uint8_t rxbuf[RX_BUF_SIZE];
volatile data_format_t usart_data;
static ota_transaction_info_t saved_transaction;
static uint8_t has_transaction, fail_verifying_once, fail_valid_once, fail_clear_once;
static uint32_t ack_calls, nack_calls, verifying_calls, valid_calls, clear_calls, jump_calls;
static uint32_t state_error;
/* PRODUCTION_GLOBALS */

void ACK(void) { ack_calls++; }
void NACK(void) { nack_calls++; }
uint8_t ota_transaction_load_latest(ota_transaction_info_t *out)
{
    if(has_transaction) *out=saved_transaction;
    return has_transaction;
}
uint8_t ota_transaction_append_state(ota_transaction_state_t next)
{
    if(next==OTA_TRANSACTION_STATE_VERIFYING)
    {
        verifying_calls++;
        if(saved_transaction.state!=OTA_TRANSACTION_STATE_WRITING) return 0U;
        if(fail_verifying_once) { fail_verifying_once=0U; return 0U; }
    }
    else if(next==OTA_TRANSACTION_STATE_VALID)
    {
        valid_calls++;
        if(saved_transaction.state!=OTA_TRANSACTION_STATE_VERIFYING) return 0U;
        if(fail_valid_once) { fail_valid_once=0U; return 0U; }
    }
    else return 0U;
    saved_transaction.state=next;
    return 1U;
}
uint8_t flash_clear_flag(uint32_t address)
{
    clear_calls++;
    if(address!=OTA_FLAG_ADDR) state_error=1U;
    if(fail_clear_once) { fail_clear_once=0U; return 0U; }
    return 1U;
}
void jump_to_app(void) { jump_calls++; }

/* PRODUCTION_FUNCTIONS */

static void store_le16(uint32_t address, uint16_t value)
{
    *(volatile uint8_t *)address=(uint8_t)value;
    *(volatile uint8_t *)(address+1U)=(uint8_t)(value>>8);
}
static void store_le32(uint32_t address, uint32_t value)
{
    store_le16(address,(uint16_t)value);
    store_le16(address+2U,(uint16_t)(value>>16));
}
static void make_image(uint32_t version, uint32_t payload_size)
{
    uint32_t index;
    for(index=0U;index<OTA_IMAGE_HEADER_SIZE+payload_size;index++)
        *(volatile uint8_t *)(APP_ADDR+index)=0xA5U;
    store_le32(APP_ADDR+OTA_IMAGE_MAGIC_OFFSET,OTA_IMAGE_MAGIC);
    store_le16(APP_ADDR+OTA_IMAGE_HEADER_VERSION_OFFSET,OTA_IMAGE_HEADER_VERSION);
    store_le16(APP_ADDR+OTA_IMAGE_HEADER_SIZE_OFFSET,OTA_IMAGE_HEADER_SIZE);
    store_le32(APP_ADDR+OTA_IMAGE_TARGET_ID_OFFSET,OTA_IMAGE_TARGET_ID);
    store_le32(APP_ADDR+OTA_IMAGE_FW_VERSION_OFFSET,version);
    store_le32(APP_ADDR+OTA_IMAGE_PAYLOAD_SIZE_OFFSET,payload_size);
    store_le32(APP_VECTOR_ADDR,0x20005000U);
    store_le32(APP_VECTOR_ADDR+4U,APP_VECTOR_ADDR+9U);
    store_le32(APP_ADDR+OTA_IMAGE_PAYLOAD_CRC32_OFFSET,flash_calc_crc(APP_VECTOR_ADDR,payload_size));
    store_le32(APP_ADDR+OTA_IMAGE_HEADER_CRC32_OFFSET,flash_calc_crc(APP_ADDR,OTA_IMAGE_HEADER_CRC32_OFFSET));
}
static void send_end(uint32_t crc)
{
    uint8_t index;
    for(index=0U;index<4U;index++) rxbuf[index]=(uint8_t)(crc>>(index*8U));
    process_rescue_end();
}
static void expect_state(ota_transaction_state_t expected)
{
    if(saved_transaction.state!=expected) state_error=1U;
}

uint32_t test_entry(uint32_t scenario)
{
    uint32_t crc;
    ack_calls=nack_calls=verifying_calls=valid_calls=clear_calls=jump_calls=state_error=0U;
    has_transaction=1U;
    fail_verifying_once=fail_valid_once=fail_clear_once=0U;
    saved_transaction.state=OTA_TRANSACTION_STATE_WRITING;
    saved_transaction.firmware_version=12U;
    saved_transaction.total_size=272U;
    saved_transaction.payload_crc32=0U;
    total_len=272U;
    write_add=APP_ADDR+total_len;
    usart_data.lenth=4U;
    make_image(12U,16U);
    switch(scenario)
    {
        case 1: make_image(11U,16U); break;
        case 2: make_image(12U,24U); break;
        case 3: saved_transaction.total_size=280U; break;
        case 5: saved_transaction.state=OTA_TRANSACTION_STATE_VERIFYING; break;
        case 6: saved_transaction.state=OTA_TRANSACTION_STATE_VALID; break;
        case 7: fail_valid_once=1U; break;
        case 8: fail_clear_once=1U; break;
        case 9: fail_verifying_once=1U; break;
        case 11: *(volatile uint8_t *)(APP_ADDR+100U)=0U; break;
        case 12: *(volatile uint8_t *)(APP_VECTOR_ADDR+12U)=0U; break;
        case 13: usart_data.lenth=3U; break;
        case 14: write_add--; break;
        case 15: has_transaction=0U; break;
        case 16: saved_transaction.state=OTA_TRANSACTION_STATE_NONE; break;
        case 17:
            saved_transaction.state=OTA_TRANSACTION_STATE_VALID;
            make_image(11U,16U); break;
        case 18: saved_transaction.state=OTA_TRANSACTION_STATE_VALID; break;
        case 19: total_len=0U; write_add=0U; break;
    }
    crc=flash_calc_crc(APP_ADDR,272U);
    if(scenario==4U || scenario==18U) send_end(crc^1U);
    else send_end(crc);

    if(scenario==4U || scenario==7U || scenario==8U || scenario==9U
        || scenario==10U || scenario==11U || scenario==12U)
    {
        if(scenario==4U || scenario==7U || scenario==11U || scenario==12U)
            expect_state(OTA_TRANSACTION_STATE_VERIFYING);
        if(scenario==8U) expect_state(OTA_TRANSACTION_STATE_VALID);
        if(scenario==9U) expect_state(OTA_TRANSACTION_STATE_WRITING);
        if(scenario==11U || scenario==12U) make_image(12U,16U);
        send_end(flash_calc_crc(APP_ADDR,272U));
        expect_state(OTA_TRANSACTION_STATE_VALID);
    }
    return ack_calls | (nack_calls<<4) | (verifying_calls<<8) | (valid_calls<<12)
        | (clear_calls<<16) | (jump_calls<<20) | (state_error<<31);
}
