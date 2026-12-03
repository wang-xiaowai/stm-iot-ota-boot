#include "ota_transport.h"
#include "ota_transport_protocol.h"

#define CHECK(test) do { if(!(test))return __LINE__; } while(0)
static uint32_t now_ms,query_count,scenario_id,reports;
static const char *current,*following;
static uint32_t current_at,following_at;
static usart_t port;

uint32_t usart_timeout_start(void) { return now_ms; }
uint32_t usart_timeout_elapsed_ms(uint32_t start) { return now_ms-start; }
void usart_init(usart_t *p) { (void)p; }
void usart_receive_interrupt_enable(usart_t *p,FunctionalState enabled) { (void)p;(void)enabled; }
uint8_t usart_polling_timeout_init(void) { return 1U; }
void usart_discard_received_bytes(usart_t *p) { (void)p;now_ms+=20U; }
static void schedule(const char *first,uint32_t first_at,const char *second,uint32_t second_at)
{
    current=first;current_at=first_at;following=second;following_at=second_at;
}
static const char info[]="\r\n+STMOTAINFO:1,8A122940,18,41568,B4CEF3D5,256\r\n\r\nOK\r\n";
void usart_send_string(usart_t *p,const char *command)
{
    (void)p;(void)command;query_count++;
    if(scenario_id==0U && query_count==1U)
        schedule("\r\nbusy p...\r\n",now_ms+2U,"\r\n+CWJAP:3\r\n\r\nERROR\r\n",7000U);
    else if(scenario_id==9U && query_count==1U)
        schedule("\r\nbusy p...\r\n",now_ms+2U,"\r\nOK\r\n",19960U);
    else if(scenario_id==1U)
        schedule("\r\nbusy p...\r\n",now_ms+2U,0,0U);
    else if(scenario_id==2U)
        schedule("\r\nOK\r\n",now_ms+2U,0,0U);
    else if(scenario_id==3U)
        schedule("\r\nbusy p...\r\n",now_ms+2U,"\r\nOK\r\n",now_ms+40U);
    else if(scenario_id==4U)
        schedule("\r\n+STMOTAINFO:1,8A122940,18,41568,B4CEF3D5,256\r\n",now_ms+2U,0,0U);
    else schedule(info,now_ms+2U,0,0U);
}
void usart_send_bytes(usart_t *p,const uint8_t *data,uint16_t size) { (void)p;(void)data;(void)size; }
uint8_t usart_receive_byte_timeout(usart_t *p,uint8_t *data,uint32_t timeout)
{
    (void)p;
    if(timeout==0U)return 0U;
    if(scenario_id==5U) { now_ms++;*data='x';return 1U; }
    if(current!=0 && *current=='\0') {
        current=following;current_at=following_at;following=0;
    }
    if(current!=0 && current_at<=now_ms+timeout) {
        if(current_at>now_ms)now_ms=current_at;
        *data=(uint8_t)*current++;current_at=now_ms+1U;return 1U;
    }
    now_ms+=timeout;return 0U;
}
static void report(ota_transport_result_t result)
{
    if(result==OTA_TRANSPORT_BUSY)reports++;
}
uint32_t test_entry(uint32_t scenario)
{
    ota_transport_info_t cached;
    ota_transport_result_t result;
    scenario_id=(scenario==7U || scenario==8U)?1U:scenario;
    now_ms=query_count=reports=0U;current=following=0;
    result=ota_transport_get_info_ready(&port,&cached,report);
    CHECK(now_ms<=STMOTA_INFO_TOTAL_TIMEOUT_MS);
    if(scenario==0U) {
        CHECK(result==OTA_TRANSPORT_OK && query_count==2U && reports==1U);
        CHECK(now_ms>=7000U && cached.firmware_version==18U && cached.payload_crc32==0xB4CEF3D5UL);
    } else if(scenario==1U) {
        CHECK(result==OTA_TRANSPORT_TIMEOUT && query_count==1U && reports==1U);
        CHECK(now_ms==STMOTA_INFO_TOTAL_TIMEOUT_MS);
    } else if(scenario==2U) {
        CHECK(result==OTA_TRANSPORT_BAD_FORMAT && query_count==STMOTA_REQUEST_MAX_RETRY);
    } else if(scenario==3U) {
        CHECK(result==OTA_TRANSPORT_TIMEOUT && reports>3U && now_ms==STMOTA_INFO_TOTAL_TIMEOUT_MS);
    } else if(scenario==4U) {
        CHECK(result==OTA_TRANSPORT_TIMEOUT && query_count==STMOTA_REQUEST_MAX_RETRY);
    } else if(scenario==5U) {
        CHECK(result==OTA_TRANSPORT_TIMEOUT && query_count==0U && now_ms==300U);
    } else if(scenario==7U || scenario==8U) {
        CHECK(result==OTA_TRANSPORT_TIMEOUT && now_ms==STMOTA_INFO_TOTAL_TIMEOUT_MS);
        scenario_id=6U;
        if(scenario==7U)result=ota_transport_get_info(&port,&cached);
        else result=ota_transport_get_info_ready(&port,&cached,report);
        CHECK(result==OTA_TRANSPORT_OK && query_count==2U && cached.firmware_version==18U);
    } else if(scenario==9U) {
        CHECK(result==OTA_TRANSPORT_TIMEOUT && query_count==2U && now_ms==STMOTA_INFO_TOTAL_TIMEOUT_MS);
    } else {
        CHECK(result==OTA_TRANSPORT_OK && query_count==1U);
    }
    return 0U;
}
