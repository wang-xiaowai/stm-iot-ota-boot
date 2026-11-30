/* Hardware stubs for executing the real Boot upgrade control flow in emulation. */
#include "flash.h"
#include "ota_transaction.h"
#include "ota_transport.h"
#include "ota_transport_protocol.h"

#define ota_test_failpoint(point) ((void)0)
static ota_transaction_info_t saved;
static ota_transport_info_t cached;
usart_t c3_transport_usart;
static uint8_t has_record, image_valid, transport_ok, info_ok, clear_ok;
static uint32_t clear_calls, jump_calls, start_calls;

void __aeabi_memclr4(void *ptr, uint32_t size)
{
    uint8_t *p=(uint8_t *)ptr;
    while(size--) *p++=0;
}
uint8_t ota_transaction_load_latest(ota_transaction_info_t *out)
{
    if(has_record) *out=saved;
    return has_record;
}
uint8_t ota_transport_begin(usart_t *port) { return transport_ok; }
static uint8_t c3_query_info_with_retry(ota_transport_info_t *out)
{
    if(info_ok) *out=cached;
    return info_ok;
}
static uint8_t app_image_is_valid(void) { return image_valid; }
static uint32_t flash_read_le32(uint32_t address) { return 12U; }
static uint8_t app_image_matches_info(const ota_transport_info_t *info)
{
    return image_valid && info->firmware_version==12U
        && info->total_size==4096U && info->payload_crc32==0x12345678U;
}
uint8_t flash_clear_flag(uint32_t address)
{
    if(address!=OTA_REQUEST_ADDR) return 0U;
    clear_calls++;
    return clear_ok;
}
void jump_to_app(void) { jump_calls++; }
uint8_t ota_transaction_start(uint32_t version, uint32_t size, uint32_t crc)
{
    start_calls++;
    return 1U;
}
uint8_t ota_transaction_append_state(ota_transaction_state_t next) { return 1U; }
static uint8_t c3_download_image(const ota_transport_info_t *info) { return 0U; }

/* The Python runner inserts unchanged production functions here. */
/* PRODUCTION_FUNCTIONS */

uint32_t test_entry(uint32_t scenario)
{
    uint8_t result;
    has_record=image_valid=transport_ok=info_ok=clear_ok=1U;
    clear_calls=jump_calls=start_calls=0U;
    saved.state=OTA_TRANSACTION_STATE_VALID;
    saved.firmware_version=cached.firmware_version=12U;
    saved.total_size=cached.total_size=4096U;
    saved.payload_crc32=cached.payload_crc32=0x12345678U;
    switch(scenario)
    {
        case 1: info_ok=0U; break;
        case 2: transport_ok=0U; break;
        case 3: cached.firmware_version=13U; break;
        case 4: has_record=0U; break;
        case 5: saved.firmware_version=11U; break;
        case 6: saved.total_size++; info_ok=0U; break;
        case 7: saved.payload_crc32++; info_ok=0U; break;
        case 8: image_valid=0U; info_ok=0U; break;
        case 9: saved.state=OTA_TRANSACTION_STATE_WRITING; info_ok=0U; break;
        case 10: saved.state=OTA_TRANSACTION_STATE_VERIFYING; info_ok=0U; break;
        case 11: clear_ok=0U; break;
        case 12: cached.firmware_version=11U; break;
        case 13: saved.state=OTA_TRANSACTION_STATE_WRITING; break;
        case 14: saved.state=OTA_TRANSACTION_STATE_VERIFYING; break;
        case 15: has_record=0U; cached.firmware_version=13U; break;
        case 16: saved.firmware_version=11U; info_ok=0U; break;
        case 17: saved.payload_crc32=0U; info_ok=0U; break;
        case 18: saved.payload_crc32=0U; cached.firmware_version=13U; break;
        case 19: saved.state=OTA_TRANSACTION_STATE_WRITING; saved.payload_crc32=0U; break;
        case 20: saved.state=OTA_TRANSACTION_STATE_VERIFYING; saved.payload_crc32=0U; break;
        case 21: saved.state=OTA_TRANSACTION_STATE_WRITING; saved.firmware_version=11U; break;
        case 22: saved.state=OTA_TRANSACTION_STATE_VERIFYING; saved.total_size++; break;
        case 23: image_valid=0U; break;
        case 24: saved.payload_crc32=0U; cached.payload_crc32++; cached.total_size++; break;
    }
    result=run_c3_upgrade();
    return result | (clear_calls<<8) | (jump_calls<<16) | (start_calls<<24);
}
