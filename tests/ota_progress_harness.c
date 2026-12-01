#include "ota_progress.h"

#define CHECK(condition) do { if(!(condition)) return __LINE__; } while(0)
#define META ((uint8_t *)OTA_PROGRESS_ADDR)
#define APP ((uint8_t *)OTA_PROGRESS_APP_ADDR)

static int program_budget;
static int read_budget;
static uint32_t erase_count,program_count,verify_count;
static uint8_t erase_failure,dirty_erase,torn_halfword,reject_image;
static ota_progress_image_t image;
static ota_progress_flash_t flash;

/* 独立仿真环境没有启动库，显式提供编译器生成的结构体复制函数。 */
void __aeabi_memcpy(void *dst,const void *src,uint32_t length)
{
    uint8_t *d=dst;const uint8_t *s=src;
    while(length--) *d++=*s++;
}
void __aeabi_memcpy4(void *dst,const void *src,uint32_t length)
{
    __aeabi_memcpy(dst,src,length);
}
void __aeabi_memclr4(void *dst,uint32_t length)
{
    uint8_t *d=dst;while(length--) *d++=0U;
}

static void write16(uint8_t *p,uint16_t value)
{
    p[0]=(uint8_t)value;p[1]=(uint8_t)(value>>8);
}
static void write32(uint8_t *p,uint32_t value)
{
    write16(p,(uint16_t)value);write16(p+2,(uint16_t)(value>>16));
}
static uint32_t read32(const uint8_t *p)
{
    return p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
}

static uint8_t mock_read(void *context,uint32_t address,uint8_t *data,uint32_t length)
{
    uint32_t i;
    (void)context;
    if(read_budget==0) return 0U;
    if(read_budget>0) read_budget--;
    if(address<OTA_PROGRESS_ADDR || address>=0x08010000UL || length>0x08010000UL-address)
        return 0U;
    for(i=0U;i<length;i++) data[i]=((const uint8_t *)address)[i];
    return 1U;
}

static uint8_t mock_erase(void *context,uint32_t address)
{
    uint32_t i;
    (void)context;
    erase_count++;
    if(address!=OTA_PROGRESS_ADDR || erase_failure) return 0U;
    for(i=0U;i<OTA_PROGRESS_SIZE;i++) META[i]=0xFFU;
    if(dirty_erase) META[OTA_PROGRESS_SIZE-1U]=0U;
    return 1U;
}

static uint8_t mock_program(void *context,uint32_t address,uint16_t value)
{
    uint16_t *target=(uint16_t *)address;
    (void)context;
    if(address<OTA_PROGRESS_ADDR || address>=OTA_PROGRESS_ADDR+OTA_PROGRESS_SIZE
        || (address&1U)!=0U || *target!=0xFFFFU) return 0U;
    if(program_budget==0) {
        /* 模拟掉电时半字只完成部分位编程，包含 commit 半字写了一半的情况。 */
        if(torn_halfword) *target=(uint16_t)(value|0xFF00U);
        return 0U;
    }
    if(program_budget>0) program_budget--;
    *target=value;program_count++;
    return 1U;
}

static void setup(uint32_t total_size)
{
    uint32_t i;
    program_budget=-1;read_budget=-1;erase_count=0U;program_count=0U;verify_count=0U;
    erase_failure=0U;dirty_erase=0U;torn_halfword=0U;reject_image=0U;
    for(i=0U;i<OTA_PROGRESS_SIZE;i++) META[i]=0xFFU;
    for(i=0U;i<OTA_IMAGE_MAX_TOTAL_SIZE;i++) APP[i]=(uint8_t)(i*37U+i/1024U);
    for(i=0U;i<OTA_IMAGE_HEADER_SIZE;i++) APP[i]=0U;
    write32(APP,OTA_IMAGE_MAGIC);
    write16(APP+4,OTA_IMAGE_HEADER_VERSION);write16(APP+6,OTA_IMAGE_HEADER_SIZE);
    write32(APP+8,OTA_IMAGE_TARGET_ID);write32(APP+12,18U);
    write32(APP+16,total_size-OTA_IMAGE_HEADER_SIZE);
    write32(APP+256,0x20005000UL);write32(APP+260,0x08004101UL);
    image.firmware_version=18U;image.total_size=total_size;
    image.payload_crc32=ota_progress_crc32(APP+256,total_size-256U);
    write32(APP+20,image.payload_crc32);
    write32(APP+252,ota_progress_crc32(APP,252U));
    flash.context=0;flash.read=mock_read;flash.erase_page=mock_erase;
    flash.program_halfword=mock_program;
}

/* 验证回调使用实际 Flash 数据，不能固定返回成功。 */
static uint8_t verify_image(void *context,const ota_progress_image_t *expected)
{
    uint32_t size=read32(APP+16),msp=read32(APP+256),reset=read32(APP+260);
    (void)context;verify_count++;
    return !reject_image && read32(APP)==OTA_IMAGE_MAGIC
        && APP[4]==OTA_IMAGE_HEADER_VERSION && APP[5]==0U
        && APP[6]==0U && APP[7]==1U && read32(APP+8)==OTA_IMAGE_TARGET_ID
        && read32(APP+12)==expected->firmware_version && size==expected->total_size-256U
        && read32(APP+20)==expected->payload_crc32
        && read32(APP+252)==ota_progress_crc32(APP,252U)
        && ota_progress_crc32(APP+256,size)==expected->payload_crc32
        && msp>=0x20000000UL && msp<=0x20005000UL && (msp&7U)==0U
        && (reset&1U)!=0U && (reset&~1U)>=0x08004100UL
        && (reset&~1U)<OTA_PROGRESS_APP_ADDR+expected->total_size;
}

static uint32_t page_crc(uint16_t page)
{
    uint32_t offset=(uint32_t)page*1024U,length=image.total_size-offset;
    if(length>1024U) length=1024U;
    return ota_progress_crc32(APP+offset,length);
}

static ota_progress_result_t finish_pages(void)
{
    uint16_t page,total=(uint16_t)((image.total_size+1023U)/1024U);
    ota_progress_result_t result;
    for(page=1U;page<total;page++) {
        result=ota_progress_append_page(&flash,page,page_crc(page));
        if(result!=OTA_PROGRESS_OK) return result;
    }
    return ota_progress_append_page(&flash,0U,page_crc(0U));
}

static void raw_record(uint16_t slot,uint16_t type,uint16_t page,uint32_t crc)
{
    uint8_t *record=META+32U+(uint32_t)slot*16U;
    write16(record,type);write16(record+2,page);write32(record+4,crc);
    write32(record+8,ota_progress_crc32(record,8U));write32(record+12,OTA_PROGRESS_COMMIT);
}

uint32_t test_entry(uint32_t scenario)
{
    ota_progress_info_t info;
    uint32_t before,i;uint16_t slot;
    setup(2501U);
    if(scenario==0U) {
        CHECK(ota_progress_crc32((const uint8_t *)"123456789",9U)==0xCBF43926UL);
        CHECK(ota_progress_crc32(0,0U)==0U);
        return 0U;
    }
    if(scenario==1U) {
        CHECK(ota_progress_load(&flash,&info)==OTA_PROGRESS_EMPTY);
        CHECK(ota_progress_begin(&flash,&image)==OTA_PROGRESS_OK);
        CHECK(ota_progress_load(&flash,&info)==OTA_PROGRESS_OK);
        CHECK(info.state==OTA_PROGRESS_WRITING && info.total_pages==3U);
        CHECK(info.completed_pages==0U && info.completed_bytes==0U && info.next_page==1U);
        CHECK(info.next_offset==1024U && info.used_slots==0U && info.image.payload_crc32==image.payload_crc32);
        CHECK(erase_count==1U && program_count==16U);
        return 0U;
    }
    if(scenario==2U) {
        CHECK(ota_progress_begin(0,&image)==OTA_PROGRESS_BAD_ARGUMENT);
        CHECK(ota_progress_begin(&flash,0)==OTA_PROGRESS_BAD_ARGUMENT);
        image.total_size=263U;CHECK(ota_progress_begin(&flash,&image)==OTA_PROGRESS_BAD_ARGUMENT);
        image.total_size=49153U;CHECK(ota_progress_begin(&flash,&image)==OTA_PROGRESS_BAD_ARGUMENT);
        CHECK(erase_count==0U);
        return 0U;
    }
    if(scenario>=100U && scenario<132U) {
        program_budget=(int)((scenario-100U)%16U);torn_halfword=(uint8_t)((scenario-100U)/16U);
        CHECK(ota_progress_begin(&flash,&image)==OTA_PROGRESS_IO_ERROR);
        CHECK(ota_progress_load(&flash,&info)==((scenario==100U)?OTA_PROGRESS_EMPTY:OTA_PROGRESS_BAD_HEADER));
        program_budget=-1;
        CHECK(ota_progress_begin(&flash,&image)==OTA_PROGRESS_OK);
        CHECK(ota_progress_load(&flash,&info)==OTA_PROGRESS_OK && info.completed_pages==0U);
        return 0U;
    }
    if(scenario==16U) {
        erase_failure=1U;CHECK(ota_progress_begin(&flash,&image)==OTA_PROGRESS_IO_ERROR);
        erase_failure=0U;dirty_erase=1U;
        CHECK(ota_progress_begin(&flash,&image)==OTA_PROGRESS_IO_ERROR && program_count==0U);
        return 0U;
    }
    CHECK(ota_progress_begin(&flash,&image)==OTA_PROGRESS_OK);
    if(scenario>=200U && scenario<216U) {
        program_budget=(int)((scenario-200U)%8U);torn_halfword=(uint8_t)((scenario-200U)/8U);
        CHECK(ota_progress_append_page(&flash,1U,page_crc(1U))==OTA_PROGRESS_IO_ERROR);
        CHECK(ota_progress_load(&flash,&info)==OTA_PROGRESS_OK && info.completed_pages==0U);
        before=info.used_slots;CHECK(before==(scenario==200U?0U:1U));
        program_budget=-1;
        CHECK(ota_progress_append_page(&flash,1U,page_crc(1U))==OTA_PROGRESS_OK);
        CHECK(ota_progress_load(&flash,&info)==OTA_PROGRESS_OK && info.completed_pages==1U);
        CHECK(info.used_slots==before+1U && erase_count==1U);
        return 0U;
    }
    if(scenario>=300U && scenario<316U) {
        CHECK(finish_pages()==OTA_PROGRESS_OK);
        program_budget=(int)((scenario-300U)%8U);torn_halfword=(uint8_t)((scenario-300U)/8U);
        CHECK(ota_progress_append_valid(&flash,verify_image,0)==OTA_PROGRESS_IO_ERROR);
        CHECK(ota_progress_load(&flash,&info)==OTA_PROGRESS_OK && info.state==OTA_PROGRESS_VERIFYING);
        before=info.used_slots;program_budget=-1;
        CHECK(ota_progress_append_valid(&flash,verify_image,0)==OTA_PROGRESS_OK);
        CHECK(ota_progress_load(&flash,&info)==OTA_PROGRESS_OK && info.state==OTA_PROGRESS_VALID);
        CHECK(info.used_slots==before+1U && erase_count==1U);
        return 0U;
    }
    switch(scenario) {
    case 3:
        CHECK(ota_progress_append_page(&flash,0U,page_crc(0U))==OTA_PROGRESS_BAD_ORDER);
        CHECK(ota_progress_append_page(&flash,2U,page_crc(2U))==OTA_PROGRESS_BAD_ORDER);
        CHECK(ota_progress_append_page(&flash,1U,page_crc(1U))==OTA_PROGRESS_OK);
        CHECK(ota_progress_load(&flash,&info)==OTA_PROGRESS_OK && info.next_page==2U && info.completed_bytes==1024U);
        CHECK(ota_progress_append_page(&flash,2U,page_crc(2U))==OTA_PROGRESS_OK);
        CHECK(ota_progress_load(&flash,&info)==OTA_PROGRESS_OK && info.next_page==0U && info.next_offset==0U);
        CHECK(info.completed_bytes==1477U);
        CHECK(ota_progress_append_page(&flash,0U,page_crc(0U))==OTA_PROGRESS_OK);
        CHECK(ota_progress_load(&flash,&info)==OTA_PROGRESS_OK && info.state==OTA_PROGRESS_VERIFYING);
        CHECK(info.completed_bytes==2501U && info.next_offset==2501U && info.next_page==OTA_PROGRESS_NO_PAGE);
        break;
    case 4:
        APP[2501]^=1U;
        CHECK(finish_pages()==OTA_PROGRESS_OK);
        CHECK(ota_progress_check_pages(&flash)==OTA_PROGRESS_OK);
        break;
    case 5:
        CHECK(ota_progress_append_page(&flash,1U,page_crc(1U))==OTA_PROGRESS_OK);
        before=program_count;
        CHECK(ota_progress_append_page(&flash,1U,page_crc(1U))==OTA_PROGRESS_OK);
        CHECK(ota_progress_append_page(&flash,1U,page_crc(1U)^1U)==OTA_PROGRESS_CONFLICT);
        CHECK(program_count==before);
        break;
    case 6:
        before=page_crc(1U);APP[1024]^=1U;
        CHECK(ota_progress_append_page(&flash,1U,before)==OTA_PROGRESS_VERIFY_FAILED);
        APP[1024]^=1U;
        CHECK(ota_progress_append_page(&flash,1U,before)==OTA_PROGRESS_OK);
        APP[1024]^=1U;
        CHECK(ota_progress_check_pages(&flash)==OTA_PROGRESS_VERIFY_FAILED);
        CHECK(ota_progress_append_page(&flash,1U,before)==OTA_PROGRESS_VERIFY_FAILED);
        break;
    case 7:
        CHECK(ota_progress_append_valid(&flash,verify_image,0)==OTA_PROGRESS_BAD_ORDER && verify_count==0U);
        CHECK(ota_progress_append_valid(&flash,0,0)==OTA_PROGRESS_BAD_ARGUMENT);
        break;
    case 8:
        CHECK(finish_pages()==OTA_PROGRESS_OK);reject_image=1U;
        CHECK(ota_progress_append_valid(&flash,verify_image,0)==OTA_PROGRESS_VERIFY_FAILED);
        CHECK(ota_progress_load(&flash,&info)==OTA_PROGRESS_OK && info.state==OTA_PROGRESS_VERIFYING);
        reject_image=0U;
        CHECK(ota_progress_append_valid(&flash,verify_image,0)==OTA_PROGRESS_OK);
        before=program_count;
        CHECK(ota_progress_append_valid(&flash,verify_image,0)==OTA_PROGRESS_OK && program_count==before);
        CHECK(ota_progress_load(&flash,&info)==OTA_PROGRESS_OK && info.state==OTA_PROGRESS_VALID && info.used_slots==4U);
        APP[1024]^=1U;
        CHECK(ota_progress_append_valid(&flash,verify_image,0)==OTA_PROGRESS_VERIFY_FAILED);
        break;
    case 9:
        META[8]^=1U;
        info.completed_pages=99U;
        CHECK(ota_progress_load(&flash,&info)==OTA_PROGRESS_BAD_HEADER && info.completed_pages==99U);
        break;
    case 10:
        raw_record(0U,OTA_PROGRESS_PAGE_DONE,1U,page_crc(1U));META[40]^=1U;
        CHECK(ota_progress_load(&flash,&info)==OTA_PROGRESS_BAD_RECORD);
        break;
    case 11:
        raw_record(0U,OTA_PROGRESS_PAGE_DONE,0U,page_crc(0U));
        CHECK(ota_progress_load(&flash,&info)==OTA_PROGRESS_BAD_ORDER);
        break;
    case 12:
        raw_record(0U,99U,1U,0U);
        CHECK(ota_progress_load(&flash,&info)==OTA_PROGRESS_BAD_RECORD);
        break;
    case 13:
        for(slot=0U;slot<OTA_PROGRESS_SLOT_COUNT;slot++) META[32U+(uint32_t)slot*16U]=0U;
        CHECK(ota_progress_append_page(&flash,1U,page_crc(1U))==OTA_PROGRESS_FULL && erase_count==1U);
        break;
    case 14:
        setup(49152U);CHECK(ota_progress_begin(&flash,&image)==OTA_PROGRESS_OK);
        CHECK(finish_pages()==OTA_PROGRESS_OK);
        CHECK(ota_progress_append_valid(&flash,verify_image,0)==OTA_PROGRESS_OK);
        CHECK(ota_progress_load(&flash,&info)==OTA_PROGRESS_OK && info.used_slots==49U);
        CHECK(info.total_pages==48U && info.completed_pages==48U && info.completed_bytes==49152U);
        break;
    case 15:
        setup(264U);CHECK(ota_progress_begin(&flash,&image)==OTA_PROGRESS_OK);
        CHECK(ota_progress_load(&flash,&info)==OTA_PROGRESS_OK && info.next_page==0U && info.next_offset==0U);
        CHECK(finish_pages()==OTA_PROGRESS_OK);
        CHECK(ota_progress_append_valid(&flash,verify_image,0)==OTA_PROGRESS_OK);
        break;
    case 17:
        write32(META,0x4A4C5458UL);
        CHECK(ota_progress_load(&flash,&info)==OTA_PROGRESS_BAD_HEADER);
        break;
    case 18:
        raw_record(0U,OTA_PROGRESS_VALID_RECORD,OTA_PROGRESS_NO_PAGE,0U);
        CHECK(ota_progress_load(&flash,&info)==OTA_PROGRESS_BAD_ORDER);
        break;
    case 19:
        CHECK(finish_pages()==OTA_PROGRESS_OK);
        raw_record(3U,OTA_PROGRESS_VALID_RECORD,OTA_PROGRESS_NO_PAGE,0U);
        raw_record(4U,OTA_PROGRESS_PAGE_DONE,0U,page_crc(0U));
        CHECK(ota_progress_load(&flash,&info)==OTA_PROGRESS_BAD_ORDER);
        break;
    case 20:
        read_budget=0;CHECK(ota_progress_load(&flash,&info)==OTA_PROGRESS_IO_ERROR);
        read_budget=-1;CHECK(finish_pages()==OTA_PROGRESS_OK);
        image.payload_crc32^=1U;
        write32(META+16,image.payload_crc32);write32(META+24,ota_progress_crc32(META,24U));
        CHECK(ota_progress_append_valid(&flash,verify_image,0)==OTA_PROGRESS_VERIFY_FAILED);
        break;
    case 21:
        /* 槽尾高水位必须保留：空洞和撕裂槽均不能使新记录覆盖旧数据。 */
        META[32U+2U*16U]=0U;
        CHECK(ota_progress_append_page(&flash,1U,page_crc(1U))==OTA_PROGRESS_OK);
        CHECK(ota_progress_load(&flash,&info)==OTA_PROGRESS_OK && info.used_slots==4U && info.completed_pages==1U);
        break;
    case 22:
        for(i=0U;i<OTA_PROGRESS_SIZE;i++) META[i]=0U;
        CHECK(ota_progress_begin(&flash,&image)==OTA_PROGRESS_OK);
        CHECK(ota_progress_load(&flash,&info)==OTA_PROGRESS_OK && info.used_slots==0U);
        break;
    default: return 0xFFFFFFFFUL;
    }
    return 0U;
}
