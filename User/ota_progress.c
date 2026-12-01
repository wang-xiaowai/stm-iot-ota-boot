#include "ota_progress.h"

static uint16_t get16(const uint8_t *p) { return (uint16_t)p[0]|((uint16_t)p[1]<<8); }
static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24); }
static void put16(uint8_t *p,uint16_t v) { p[0]=(uint8_t)v;p[1]=(uint8_t)(v>>8); }
static void put32(uint8_t *p,uint32_t v) { put16(p,(uint16_t)v);put16(p+2,(uint16_t)(v>>16)); }
static void zero_bytes(void *p,uint32_t n) { uint8_t *b=(uint8_t *)p;while(n--) *b++=0U; }

static uint32_t crc_update(uint32_t crc,const uint8_t *data,uint32_t length)
{
    uint32_t i;uint8_t bit;
    for(i=0U;i<length;i++) {
        crc^=data[i];
        for(bit=0U;bit<8U;bit++) crc=(crc&1U)?((crc>>1)^0xEDB88320UL):(crc>>1);
    }
    return crc;
}

uint32_t ota_progress_crc32(const uint8_t *data,uint32_t length)
{
    if(data==0 && length!=0U) return 0U;
    return crc_update(0xFFFFFFFFUL,data,length)^0xFFFFFFFFUL;
}

static uint8_t io_valid(const ota_progress_flash_t *io)
{
    return io!=0 && io->read!=0 && io->erase_page!=0 && io->program_halfword!=0;
}

static uint8_t erased(const uint8_t *data,uint32_t length)
{
    uint32_t i;for(i=0U;i<length;i++) if(data[i]!=0xFFU) return 0U;return 1U;
}

static uint32_t page_length(const ota_progress_info_t *info,uint16_t page)
{
    uint32_t remaining=info->image.total_size-(uint32_t)page*OTA_PROGRESS_PAGE_SIZE;
    return remaining<OTA_PROGRESS_PAGE_SIZE?remaining:OTA_PROGRESS_PAGE_SIZE;
}

static uint16_t expected_page(const ota_progress_info_t *info)
{
    if(info->completed_pages==info->total_pages) return OTA_PROGRESS_NO_PAGE;
    return info->completed_pages==info->total_pages-1U?0U:(uint16_t)(info->completed_pages+1U);
}

/* 每次半字写入前检查擦除态；内容先写，最后两个半字才提交 commit。 */
static ota_progress_result_t program(const ota_progress_flash_t *io,uint32_t address,const uint8_t *data,uint32_t length)
{
    uint32_t offset;uint8_t actual[2];
    if(address<OTA_PROGRESS_ADDR || (address&1U)!=0U || length==0U || (length&1U)!=0U
        || address>=OTA_PROGRESS_ADDR+OTA_PROGRESS_SIZE
        || length>OTA_PROGRESS_ADDR+OTA_PROGRESS_SIZE-address) return OTA_PROGRESS_BAD_ARGUMENT;
    for(offset=0U;offset<length;offset+=2U) {
        if(!io->read(io->context,address+offset,actual,2U) || !erased(actual,2U)
            || !io->program_halfword(io->context,address+offset,get16(data+offset))
            || !io->read(io->context,address+offset,actual,2U)
            || get16(actual)!=get16(data+offset)) return OTA_PROGRESS_IO_ERROR;
    }
    return OTA_PROGRESS_OK;
}

ota_progress_result_t ota_progress_begin(const ota_progress_flash_t *io,const ota_progress_image_t *image)
{
    uint8_t header[OTA_PROGRESS_HEADER_SIZE],check[32];uint32_t offset;
    if(!io_valid(io) || image==0 || image->total_size<OTA_IMAGE_HEADER_SIZE+8U
        || image->total_size>OTA_IMAGE_MAX_TOTAL_SIZE) return OTA_PROGRESS_BAD_ARGUMENT;
    zero_bytes(header,sizeof(header));
    put32(header,OTA_PROGRESS_MAGIC);put16(header+4,OTA_PROGRESS_SCHEMA);
    put16(header+6,OTA_PROGRESS_HEADER_SIZE);put32(header+8,image->firmware_version);
    put32(header+12,image->total_size);put32(header+16,image->payload_crc32);
    put32(header+24,ota_progress_crc32(header,24U));put32(header+28,OTA_PROGRESS_COMMIT);
    if(!io->erase_page(io->context,OTA_PROGRESS_ADDR)) return OTA_PROGRESS_IO_ERROR;
    /* 整页确认为空后才写新头，避免把旧日志归到新事务。 */
    for(offset=0U;offset<OTA_PROGRESS_SIZE;offset+=sizeof(check)) {
        if(!io->read(io->context,OTA_PROGRESS_ADDR+offset,check,sizeof(check))
            || !erased(check,sizeof(check))) return OTA_PROGRESS_IO_ERROR;
    }
    return program(io,OTA_PROGRESS_ADDR,header,sizeof(header));
}

ota_progress_result_t ota_progress_load(const ota_progress_flash_t *io,ota_progress_info_t *out)
{
    ota_progress_info_t info;uint8_t header[32],record[16];
    uint16_t slot,type,page;uint32_t crc;
    if(!io_valid(io) || out==0) return OTA_PROGRESS_BAD_ARGUMENT;
    if(!io->read(io->context,OTA_PROGRESS_ADDR,header,sizeof(header))) return OTA_PROGRESS_IO_ERROR;
    if(erased(header,sizeof(header))) return OTA_PROGRESS_EMPTY;
    if(get32(header)!=OTA_PROGRESS_MAGIC || get16(header+4)!=OTA_PROGRESS_SCHEMA
        || get16(header+6)!=OTA_PROGRESS_HEADER_SIZE || get32(header+20)!=0U
        || get32(header+28)!=OTA_PROGRESS_COMMIT
        || get32(header+24)!=ota_progress_crc32(header,24U)
        || get32(header+12)<OTA_IMAGE_HEADER_SIZE+8U
        || get32(header+12)>OTA_IMAGE_MAX_TOTAL_SIZE) return OTA_PROGRESS_BAD_HEADER;
    zero_bytes(&info,sizeof(info));
    info.image.firmware_version=get32(header+8);info.image.total_size=get32(header+12);
    info.image.payload_crc32=get32(header+16);info.state=OTA_PROGRESS_WRITING;
    info.total_pages=(uint16_t)((info.image.total_size+OTA_PROGRESS_PAGE_SIZE-1U)/OTA_PROGRESS_PAGE_SIZE);
    for(slot=0U;slot<OTA_PROGRESS_SLOT_COUNT;slot++) {
        if(!io->read(io->context,OTA_PROGRESS_ADDR+OTA_PROGRESS_HEADER_SIZE
            +(uint32_t)slot*OTA_PROGRESS_RECORD_SIZE,record,sizeof(record))) return OTA_PROGRESS_IO_ERROR;
        if(erased(record,sizeof(record))) continue;
        info.used_slots=(uint16_t)(slot+1U);
        /* 撕裂槽只能跳过，不能覆盖；完整提交但 CRC 错误则拒绝整个日志。 */
        if(get32(record+12)!=OTA_PROGRESS_COMMIT) continue;
        if(get32(record+8)!=ota_progress_crc32(record,8U)) return OTA_PROGRESS_BAD_RECORD;
        type=get16(record);page=get16(record+2);crc=get32(record+4);
        if(type==OTA_PROGRESS_PAGE_DONE) {
            if(info.state==OTA_PROGRESS_VALID || page!=expected_page(&info)
                || page>=info.total_pages) return OTA_PROGRESS_BAD_ORDER;
            info.page_crc32[page]=crc;info.completed_bytes+=page_length(&info,page);
            info.completed_pages++;
        } else if(type==OTA_PROGRESS_VALID_RECORD) {
            if(info.state==OTA_PROGRESS_VALID || info.completed_pages!=info.total_pages
                || page!=OTA_PROGRESS_NO_PAGE || crc!=0U) return OTA_PROGRESS_BAD_ORDER;
            info.state=OTA_PROGRESS_VALID;
        } else return OTA_PROGRESS_BAD_RECORD;
    }
    info.next_page=expected_page(&info);
    info.next_offset=info.next_page==OTA_PROGRESS_NO_PAGE?info.image.total_size
        :(uint32_t)info.next_page*OTA_PROGRESS_PAGE_SIZE;
    if(info.state!=OTA_PROGRESS_VALID && info.completed_pages==info.total_pages)
        info.state=OTA_PROGRESS_VERIFYING;
    *out=info;
    return OTA_PROGRESS_OK;
}

static ota_progress_result_t check_page(const ota_progress_flash_t *io,const ota_progress_info_t *info,uint16_t page,uint32_t expected_crc)
{
    uint8_t data[64];uint32_t offset=0U,length=page_length(info,page),size,crc=0xFFFFFFFFUL;
    while(offset<length) {
        size=length-offset;if(size>sizeof(data)) size=sizeof(data);
        if(!io->read(io->context,OTA_PROGRESS_APP_ADDR+(uint32_t)page*OTA_PROGRESS_PAGE_SIZE+offset,data,size))
            return OTA_PROGRESS_IO_ERROR;
        crc=crc_update(crc,data,size);offset+=size;
    }
    return (crc^0xFFFFFFFFUL)==expected_crc?OTA_PROGRESS_OK:OTA_PROGRESS_VERIFY_FAILED;
}

static ota_progress_result_t append(const ota_progress_flash_t *io,const ota_progress_info_t *info,uint16_t type,uint16_t page,uint32_t crc)
{
    uint8_t record[16];
    if(info->used_slots>=OTA_PROGRESS_SLOT_COUNT) return OTA_PROGRESS_FULL;
    zero_bytes(record,sizeof(record));put16(record,type);put16(record+2,page);put32(record+4,crc);
    put32(record+8,ota_progress_crc32(record,8U));put32(record+12,OTA_PROGRESS_COMMIT);
    return program(io,OTA_PROGRESS_ADDR+OTA_PROGRESS_HEADER_SIZE
        +(uint32_t)info->used_slots*OTA_PROGRESS_RECORD_SIZE,record,sizeof(record));
}

ota_progress_result_t ota_progress_append_page(const ota_progress_flash_t *io,uint16_t page,uint32_t crc)
{
    ota_progress_info_t info;ota_progress_result_t result;uint16_t rank;
    result=ota_progress_load(io,&info);if(result!=OTA_PROGRESS_OK) return result;
    if(page>=info.total_pages) return OTA_PROGRESS_BAD_ARGUMENT;
    rank=page==0U?(uint16_t)(info.total_pages-1U):(uint16_t)(page-1U);
    if(rank<info.completed_pages) {
        if(info.page_crc32[page]!=crc) return OTA_PROGRESS_CONFLICT;
        return check_page(io,&info,page,crc);
    }
    if(info.state!=OTA_PROGRESS_WRITING || page!=info.next_page) return OTA_PROGRESS_BAD_ORDER;
    result=check_page(io,&info,page,crc);if(result!=OTA_PROGRESS_OK) return result;
    return append(io,&info,OTA_PROGRESS_PAGE_DONE,page,crc);
}

ota_progress_result_t ota_progress_check_pages(const ota_progress_flash_t *io)
{
    ota_progress_info_t info;ota_progress_result_t result;uint16_t rank,page;
    result=ota_progress_load(io,&info);if(result!=OTA_PROGRESS_OK) return result;
    for(rank=0U;rank<info.completed_pages;rank++) {
        page=rank==info.total_pages-1U?0U:(uint16_t)(rank+1U);
        result=check_page(io,&info,page,info.page_crc32[page]);if(result!=OTA_PROGRESS_OK) return result;
    }
    return OTA_PROGRESS_OK;
}

ota_progress_result_t ota_progress_append_valid(const ota_progress_flash_t *io,ota_progress_verify_image_t verify,void *context)
{
    ota_progress_info_t info;ota_progress_result_t result;
    if(verify==0) return OTA_PROGRESS_BAD_ARGUMENT;
    result=ota_progress_load(io,&info);if(result!=OTA_PROGRESS_OK) return result;
    if(info.completed_pages!=info.total_pages) return OTA_PROGRESS_BAD_ORDER;
    result=ota_progress_check_pages(io);if(result!=OTA_PROGRESS_OK) return result;
    if(!verify(context,&info.image)) return OTA_PROGRESS_VERIFY_FAILED;
    if(info.state==OTA_PROGRESS_VALID) return OTA_PROGRESS_OK;
    return append(io,&info,OTA_PROGRESS_VALID_RECORD,OTA_PROGRESS_NO_PAGE,0U);
}
