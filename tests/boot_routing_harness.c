/* 执行实际主流程；跳 App 或进入 IAP 时停止仿真，并返回通道调用记录。 */
#include "flash.h"
#include "ota_transaction.h"
static ota_transaction_info_t saved;
static uint8_t has_record, image_valid, c3_result, clear_ok;
static uint32_t c3_calls, clear_calls, iap_calls, jump_calls, diagnostic_calls;

static __attribute__((noreturn)) void stop_test(void)
{
    uint32_t result=c3_calls | (clear_calls<<4) | (iap_calls<<8)
        | (jump_calls<<12) | (diagnostic_calls<<16);
    __asm volatile("mov r0, %0\n bx %1" : : "r"(result), "r"(0x1001U) : "r0");
    while(1) { }
}
void boot_diagnostics_run(void) { diagnostic_calls++; }
uint8_t ota_transaction_load_latest(ota_transaction_info_t *out)
{
    if(has_record) *out=saved;
    return has_record;
}
uint8_t app_image_is_valid(void) { return image_valid; }
uint8_t c3_upgrade_run(void) { c3_calls++; return c3_result; }
uint8_t flash_clear_flag(uint32_t address)
{
    clear_calls++;
    return address==OTA_REQUEST_ADDR && clear_ok;
}
void jump_to_app(void) { jump_calls++; stop_test(); }
void iap_upgrade_run(void) { iap_calls++; stop_test(); }

/* PRODUCTION_FUNCTIONS */

uint32_t test_entry(uint32_t scenario)
{
    c3_calls=clear_calls=iap_calls=jump_calls=diagnostic_calls=0U;
    has_record=image_valid=clear_ok=1U;
    c3_result=0U;
    saved.state=OTA_TRANSACTION_STATE_VALID;
    *(volatile uint32_t *)OTA_REQUEST_ADDR=OTA_FLAG_MAGIC;
    switch(scenario)
    {
        case 1: has_record=0U; break;
        case 2: has_record=0U; *(volatile uint32_t *)OTA_REQUEST_ADDR=0xFFFFFFFFU; break;
        case 3: has_record=0U; image_valid=0U; *(volatile uint32_t *)OTA_REQUEST_ADDR=0xFFFFFFFFU; break;
        case 4: saved.state=OTA_TRANSACTION_STATE_WRITING; *(volatile uint32_t *)OTA_REQUEST_ADDR=0xFFFFFFFFU; break;
        case 5: saved.state=OTA_TRANSACTION_STATE_VERIFYING; *(volatile uint32_t *)OTA_REQUEST_ADDR=0xFFFFFFFFU; break;
        case 6: c3_result=1U; break;
        case 7: c3_result=1U; clear_ok=0U; break;
        case 8: *(volatile uint32_t *)OTA_REQUEST_ADDR=0xFFFFFFFFU; break;
        case 9: image_valid=0U; *(volatile uint32_t *)OTA_REQUEST_ADDR=0xFFFFFFFFU; break;
        case 10: image_valid=0U; break;
        case 11: saved.state=OTA_TRANSACTION_STATE_WRITING; c3_result=1U; *(volatile uint32_t *)OTA_REQUEST_ADDR=0xFFFFFFFFU; break;
    }
    main();
    return 0xFFFFFFFFU;
}
