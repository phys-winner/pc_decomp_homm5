/* The byte and dword terrain arrays already serialize in one bulk write.
 * Fuse only the three writer calls and their marker bytes; never invent an
 * element marker. Foreign/aliasing streams retain the complete original. */
#include "host.h"
#include "zlib_adler_native.h"
#ifndef TERRAIN_CRC_EDITION
#define TERRAIN_CRC_EDITION 0
#endif
#ifndef HOMM5_LEGACY_UI
#define BULK_BYTE sub_004FAC50
#define BULK_WORD sub_004FACF0
#define CRC_VTABLE 0x00E93664u
#define CRC_WRITER 0x00CAB140u
#define CRC_READING 0x00412B40u
#define CRC_IAT 0x00E0A774u
#else
#if TERRAIN_CRC_EDITION == 2
#define BULK_BYTE sub_004E24A0
#define BULK_WORD sub_004E2540
#define CRC_VTABLE 0x00E0AF9Cu
#define CRC_WRITER 0x008A9A70u
#define CRC_READING 0x00AED7B0u
#define CRC_IAT 0x00DBA768u
#else
#define BULK_BYTE sub_004AED80
#define BULK_WORD sub_00411CB0
#define CRC_VTABLE 0x00DF2E0Cu
#define CRC_WRITER 0x004A64D0u
#define CRC_READING 0x00C8AEC0u
#define CRC_IAT 0x00DE3768u
#endif
#endif
extern void BULK_BYTE(void);
extern void BULK_WORD(void);
static int bulk_overlap(uint32_t a,uint64_t n,uint32_t b,uint64_t m)
{return n && m && (uint64_t)a<(uint64_t)b+m && (uint64_t)b<(uint64_t)a+n;}
static int terrain_bulk_try(unsigned stride)
{
    uint32_t entry=g_esp,stream=g_ecx;
    if(entry<128 || !void_vm_readable(entry,8) || !void_vm_readable(stream,0x34) ||
       MEM32(stream)!=CRC_VTABLE || MEM32(CRC_IAT)!=0x15001000u ||
       MEM32(CRC_VTABLE+0x28)!=CRC_WRITER || MEM32(CRC_VTABLE+0x3c)!=CRC_READING) return 0;
    uint32_t array=MEM32(entry+4),cell=MEM32(stream+0x30);
    if(!void_vm_readable(array,16) || !void_vm_writable(cell,4) ||
       bulk_overlap(cell,4,array,16) || bulk_overlap(cell,4,stream,0x34) ||
       bulk_overlap(cell,4,entry-128,136) || bulk_overlap(array,16,entry-128,136)) return 0;
    uint32_t w=MEM32(array+8),h=MEM32(array+12);
    uint64_t count=(uint64_t)w*h,bytes=count*stride;
    if(w>65536 || h>65536 || bytes>(64u<<20)) return 0;
    uint32_t source=0;
    if(count) {
        uint32_t rows=MEM32(array+4);
        if(!void_vm_readable(rows,4) || bulk_overlap(cell,4,rows,4) ||
           bulk_overlap(rows,4,entry-128,136)) return 0;
        source=MEM32(rows);
        if(!source || !void_vm_readable(source,(uint32_t)bytes) ||
           bulk_overlap(cell,4,source,bytes) || bulk_overlap(source,bytes,entry-128,136)) return 0;
    }
    /* Reading() is the admitted pure XOR AL,AL leaf. No callback/yield occurs;
     * the CRC cell cannot affect any source/metadata or saved stack value. */
    uint8_t header[11]={1,0,0,0,0,2,0,0,0,0,3};
    memcpy(header+1,&w,4);memcpy(header+6,&h,4);
    uint32_t crc=h5z_adler_tiny(MEM32(cell),header,count?11:10);
    if(count) crc=h5z_adler32(crc,GPTR(source),(uint32_t)bytes);
    MEM32(cell)=crc;
    if(count) {
        g_eax=crc;g_edx=bytes==1?MEM8(source):crc>>16;
        g_flag_k=FK_ADD;g_flag_a=entry-64u;g_flag_b=24;
        g_flag_cf=(entry-40u)<(entry-64u);
    } else {
        g_eax=0;g_edx=CRC_VTABLE;
        g_flag_k=FK_TEST;g_flag_a=0;g_flag_b=0;g_flag_cf=0;
    }
    /* Lifted local height lives in the caller's argument slot; width
     * overwrites its saved ECX slot. Both are observable on return. */
    MEM32(entry+4)=h;g_ecx=w;g_esp=entry+8;
    static uint64_t calls,total;
    ++calls;total+=bytes;
    if(void_verbose && (calls<=4 || !(calls&(calls-1))))
        void_log("[terrain-bulk-crc] calls %llu stride %u size %ux%u bytes %llu total %llu writer updates %u",
            (unsigned long long)calls,stride,w,h,(unsigned long long)bytes,
            (unsigned long long)total,count?3u:2u);
    return 1;
}
void void_terrain_byte_crc(void){if(!terrain_bulk_try(1))BULK_BYTE();}
void void_terrain_word_crc(void){if(!terrain_bulk_try(4))BULK_WORD();}
void void_terrain_byte_crc_dispatch(void){void_terrain_byte_crc();}
void void_terrain_word_crc_dispatch(void){void_terrain_word_crc();}
