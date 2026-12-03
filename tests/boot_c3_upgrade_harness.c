/* 编译完整 C3 和进度模块；模拟 ESP 缓存、App 页擦写与元数据 Flash。 */
#include "flash.h"
#include "ota_transaction.h"
#include "ota_progress_stm32.h"
#include "ota_transport.h"
#include "ota_transport_protocol.h"
#include "c3_upgrade.h"
#include "boot_ota_log.h"

#define CHECK(condition) do { if(!(condition)) return __LINE__; } while(0)
static uint8_t package[2501];
static ota_transport_info_t cache;
static ota_transaction_info_t legacy;
static uint8_t has_legacy,no_cache,bad_info,partial_write;
static uint32_t fail_offset,first_offset,reads,erases[3],metadata_erases;
usart_t c3_transport_usart;
usart_t update_usart={.usart=USART1,.baudrate=115200U};
static char log_output[4096];
static uint32_t log_length;
static uint8_t uart_flags,log_order_error;

static uint8_t log_contains(const char *text)
{
    uint32_t start,index;
    for(start=0U;start<log_length;start++) {
        for(index=0U;text[index]!='\0' && start+index<log_length;index++)
            if(log_output[start+index]!=text[index]) break;
        if(text[index]=='\0') return 1U;
    }
    return 0U;
}

void usart_init(usart_t *port) { if(port!=&update_usart) log_order_error=1U; }
void usart_receive_interrupt_enable(usart_t *port,FunctionalState enabled)
{
    if(port!=&update_usart || enabled!=DISABLE) log_order_error=1U;
}
FlagStatus USART_GetFlagStatus(USART_TypeDef *port,uint16_t flag)
{
    if(port!=USART1) log_order_error=1U;
    return (uart_flags & (flag==USART_FLAG_TXE?1U:2U))?SET:RESET;
}
void USART_SendData(USART_TypeDef *port,uint16_t data)
{
    if(port!=USART1 || log_length+1U>=sizeof(log_output)) { log_order_error=1U;return; }
    log_output[log_length++]=(char)data;log_output[log_length]='\0';
    if(data=='\n') {
        /* 日志不能先于持久化提交；每一条完成消息都必须有可加载的页面记录。 */
        uint32_t start=log_length>2U?log_length-2U:0U;
        uint32_t index=0U;
        const char *prefix="[OTA] 页已提交 ";
        ota_progress_info_t progress;
        while(start>0U && log_output[start-1U]!='\n') start--;
        while(prefix[index]!='\0' && prefix[index]==log_output[start+index]) index++;
        if(prefix[index]=='\0') {
            if(ota_progress_load(&ota_progress_stm32,&progress)!=OTA_PROGRESS_OK
                || progress.completed_pages==0U) log_order_error=1U;
        }
    }
}

void __aeabi_memcpy(void *dst,const void *src,uint32_t size)
{
    uint8_t *d=dst;const uint8_t *s=src;while(size--) *d++=*s++;
}
void __aeabi_memcpy4(void *dst,const void *src,uint32_t size) { __aeabi_memcpy(dst,src,size); }
void __aeabi_memclr4(void *dst,uint32_t size) { uint8_t *d=dst;while(size--) *d++=0U; }
static void put32(uint8_t *p,uint32_t value)
{
    for(uint32_t i=0U;i<4U;i++) p[i]=(uint8_t)(value>>(i*8U));
}
uint32_t flash_read_le32(uint32_t address)
{
    const uint8_t *p=(const uint8_t *)address;
    return p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
}
uint8_t app_image_is_valid(void)
{
    const uint8_t *app=(const uint8_t *)APP_ADDR;
    return flash_read_le32(APP_ADDR)==OTA_IMAGE_MAGIC
        && flash_read_le32(APP_ADDR+16)==sizeof(package)-256U
        && flash_read_le32(APP_ADDR+252)==ota_progress_crc32(app,252U)
        && flash_read_le32(APP_ADDR+20)==ota_progress_crc32(app+256,sizeof(package)-256U);
}
static uint8_t mock_read(void *context,uint32_t address,uint8_t *data,uint32_t size)
{
    (void)context;
    if(address<OTA_PROGRESS_ADDR || address>=APP_ADDR_END || size>APP_ADDR_END-address) return 0U;
    for(uint32_t i=0U;i<size;i++) data[i]=*(uint8_t *)(address+i);
    return 1U;
}
static uint8_t mock_erase(void *context,uint32_t address)
{
    (void)context;
    if(address!=OTA_PROGRESS_ADDR) return 0U;
    for(uint32_t i=0U;i<1024U;i++) ((uint8_t *)address)[i]=0xFFU;
    metadata_erases++;has_legacy=0U;
    return 1U;
}
static uint8_t mock_program(void *context,uint32_t address,uint16_t value)
{
    (void)context;
    if(address<OTA_PROGRESS_ADDR || address>=OTA_PROGRESS_ADDR+1024U
        || (address&1U) || *(uint16_t *)address!=0xFFFFU) return 0U;
    *(uint16_t *)address=value;return 1U;
}
const ota_progress_flash_t ota_progress_stm32={0,mock_read,mock_erase,mock_program};
uint8_t ota_transaction_load_latest(ota_transaction_info_t *out)
{
    if(has_legacy) *out=legacy;
    return has_legacy;
}
uint8_t ota_transaction_is_unfinished(const ota_transaction_info_t *info)
{
    return info->state==OTA_TRANSACTION_STATE_WRITING || info->state==OTA_TRANSACTION_STATE_VERIFYING;
}
uint8_t ota_transport_begin(usart_t *port) { (void)port;return 1U; }
ota_transport_result_t ota_transport_get_info(usart_t *port,ota_transport_info_t *out)
{
    (void)port;
    if(no_cache) return OTA_TRANSPORT_TIMEOUT;
    *out=cache;
    if(bad_info) out->total_size=0U;
    return OTA_TRANSPORT_OK;
}
ota_transport_result_t ota_transport_get_info_ready(usart_t *port,ota_transport_info_t *out,
    void (*report)(ota_transport_result_t))
{
    ota_transport_result_t result=ota_transport_get_info(port,out);
    if(result!=OTA_TRANSPORT_OK && report!=0)report(result);
    return result;
}
ota_transport_result_t ota_transport_read_block(usart_t *port,uint32_t id,uint32_t offset,
    uint16_t length,uint8_t *out)
{
    (void)port;(void)id;
    if(reads++==0U) first_offset=offset;
    if(offset>=fail_offset || offset+length>sizeof(package)) return OTA_TRANSPORT_TIMEOUT;
    for(uint32_t i=0U;i<length;i++) out[i]=package[offset+i];
    return OTA_TRANSPORT_OK;
}
void flash_write_begin(void) { }
uint8_t flash_write_data(uint32_t address,const volatile uint8_t *data,uint32_t length)
{
    uint32_t page=(address-APP_ADDR)/1024U;
    if(page>=3U || address!=APP_ADDR+page*1024U || length>1024U) return 0U;
    erases[page]++;
    for(uint32_t i=0U;i<1024U;i++) ((uint8_t *)address)[i]=0xFFU;
    if(partial_write && page==1U) length/=2U;
    for(uint32_t i=0U;i<length;i++) ((uint8_t *)address)[i]=data[i];
    return !(partial_write && page==1U);
}

uint32_t test_entry(uint32_t scenario)
{
    ota_progress_info_t progress;
    ota_progress_image_t identity;
    uint32_t i;
    for(i=0U;i<sizeof(package);i++) package[i]=(uint8_t)(i*37U);
    put32(package,OTA_IMAGE_MAGIC);put32(package+12,18U);
    put32(package+16,sizeof(package)-256U);
    cache.firmware_version=18U;cache.total_size=sizeof(package);cache.chunk_size=255U;
    cache.payload_crc32=ota_progress_crc32(package+256,sizeof(package)-256U);
    put32(package+20,cache.payload_crc32);put32(package+252,ota_progress_crc32(package,252U));
    for(i=0U;i<0xC000U;i++) ((uint8_t *)APP_ADDR)[i]=0xFFU;
    for(i=0U;i<1024U;i++) ((uint8_t *)OTA_PROGRESS_ADDR)[i]=0xFFU;
    has_legacy=no_cache=bad_info=partial_write=0U;
    metadata_erases=reads=0U;erases[0]=erases[1]=erases[2]=0U;
    fail_offset=0xFFFFFFFFUL;
    update_usart.usart=USART1;
    log_length=0U;log_output[0]='\0';uart_flags=3U;log_order_error=0U;
    if(scenario==0U) {
        CHECK(c3_upgrade_run()==1U);
        CHECK(ota_progress_load(&ota_progress_stm32,&progress)==OTA_PROGRESS_OK);
        CHECK(progress.state==OTA_PROGRESS_VALID && progress.completed_bytes==sizeof(package));
        CHECK(first_offset==1024U && erases[0]==1U && erases[1]==1U && erases[2]==1U);
        for(i=0U;i<sizeof(package);i++) CHECK(((uint8_t *)APP_ADDR)[i]==package[i]);
    } else if(scenario==1U || scenario==2U || scenario==3U || scenario==4U || scenario==9U) {
        fail_offset=2048U;
        CHECK(c3_upgrade_run()==0U);
        CHECK(ota_progress_load(&ota_progress_stm32,&progress)==OTA_PROGRESS_OK);
        CHECK(progress.completed_pages==1U && progress.next_offset==2048U && erases[0]==0U);
        fail_offset=0xFFFFFFFFUL;reads=0U;
        if(scenario==2U) cache.payload_crc32^=1U;
        if(scenario==3U) no_cache=1U;
        if(scenario==4U) ((uint8_t *)APP_ADDR)[1024]^=1U;
        log_length=0U;log_output[0]='\0';
        if(scenario==9U) {
            for(i=1U;i<OTA_PROGRESS_SLOT_COUNT;i++) ((uint8_t *)OTA_PROGRESS_ADDR)[32U+i*16U]=0U;
        }
        CHECK(c3_upgrade_run()==((scenario==2U || scenario==3U)?0U:1U));
        if(scenario==1U) CHECK(first_offset==2048U && erases[1]==1U && metadata_erases==1U);
        if(scenario==1U) CHECK(log_contains("恢复事务，已提交页CRC通过 版本=18 已提交=1/3 下一页=2 偏移=2048"));
        if(scenario==4U) CHECK(log_contains("已提交页CRC不匹配，整包重传"));
        if(scenario==2U || scenario==3U) CHECK(reads==0U && metadata_erases==1U);
        if(scenario==4U || scenario==9U) CHECK(first_offset==1024U && erases[1]==2U && metadata_erases==2U);
    } else if(scenario==5U) {
        partial_write=1U;CHECK(c3_upgrade_run()==0U);
        CHECK(!log_contains("页已提交") && !log_contains("VALID已提交"));
        CHECK(ota_progress_load(&ota_progress_stm32,&progress)==OTA_PROGRESS_OK && progress.completed_pages==0U);
        partial_write=0U;reads=0U;
        CHECK(c3_upgrade_run()==1U && first_offset==1024U && erases[1]==2U && metadata_erases==1U);
    } else if(scenario==6U) {
        has_legacy=1U;legacy.state=OTA_TRANSACTION_STATE_WRITING;
        legacy.firmware_version=18U;legacy.total_size=sizeof(package);legacy.payload_crc32=0U;
        CHECK(c3_upgrade_run()==0U && metadata_erases==0U);
        legacy.payload_crc32=cache.payload_crc32;
        CHECK(c3_upgrade_run()==1U && metadata_erases==1U);
    } else if(scenario==7U || scenario==8U) {
        identity.firmware_version=18U;identity.total_size=sizeof(package);identity.payload_crc32=cache.payload_crc32;
        CHECK(ota_progress_begin(&ota_progress_stm32,&identity)==OTA_PROGRESS_OK);
        for(i=0U;i<sizeof(package);i++) ((uint8_t *)APP_ADDR)[i]=package[i];
        CHECK(ota_progress_append_page(&ota_progress_stm32,1U,ota_progress_crc32(package+1024,1024U))==OTA_PROGRESS_OK);
        CHECK(ota_progress_append_page(&ota_progress_stm32,2U,ota_progress_crc32(package+2048,453U))==OTA_PROGRESS_OK);
        CHECK(ota_progress_append_page(&ota_progress_stm32,0U,ota_progress_crc32(package,1024U))==OTA_PROGRESS_OK);
        CHECK(c3_upgrade_run()==1U && reads==0U && metadata_erases==1U);
        if(scenario==8U) {
            no_cache=1U;CHECK(c3_upgrade_run()==0U);
            no_cache=0U;CHECK(c3_upgrade_run()==1U && reads==0U);
        }
    } else if(scenario==10U) {
        bad_info=1U;CHECK(c3_upgrade_run()==0U && metadata_erases==0U);
    } else if(scenario>=11U && scenario<=14U) {
        for(i=0U;i<sizeof(package);i++) ((uint8_t *)APP_ADDR)[i]=package[i];
        if(scenario==11U || scenario==14U) {
            has_legacy=1U;legacy.state=OTA_TRANSACTION_STATE_VALID;
            legacy.firmware_version=18U;legacy.total_size=sizeof(package);
            legacy.payload_crc32=cache.payload_crc32;
        }
        if(scenario==11U) no_cache=1U;
        if(scenario==13U) cache.firmware_version=17U;
        CHECK(c3_upgrade_run()==(scenario==14U?1U:0U));
        CHECK(metadata_erases==0U && reads==0U);
    } else if(scenario==15U) {
        fail_offset=2048U;CHECK(c3_upgrade_run()==0U);
        ((uint8_t *)OTA_PROGRESS_ADDR)[40]^=1U;
        fail_offset=0xFFFFFFFFUL;reads=0U;
        CHECK(c3_upgrade_run()==0U && metadata_erases==1U && reads==0U);
    } else if(scenario==16U || scenario==17U) {
        uart_flags=scenario==16U?0U:1U;
        CHECK(c3_upgrade_run()==1U);
        CHECK(ota_progress_load(&ota_progress_stm32,&progress)==OTA_PROGRESS_OK
            && progress.state==OTA_PROGRESS_VALID);
        if(scenario==16U) CHECK(log_length==0U);
        else CHECK(!log_contains("页已提交"));
    } else if(scenario==18U) {
        boot_ota_log_begin();
        boot_ota_log_event("数值",0xFFFFFFFFUL);
        CHECK(log_contains("数值=4294967295\r\n"));
        i=log_length;boot_ota_log_stop();
        boot_ota_log_event("停止后禁止发送",1U);
        CHECK(log_length==i);
    } else return 0xFFFFFFFFUL;
    CHECK(log_order_error==0U);
    return 0U;
}
