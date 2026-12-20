// RT_GROUP_ICON / RT_ICON references are borrowed from the verified guest
// mapping. No files are synthesized and no guest pointer becomes executable.
#include "win.h"

static uint64_t resource(RModule *mod,unsigned type,unsigned id,uint32_t *bytes) {
    uint64_t base=mod->spec->base;
    uint32_t rva=rd32(base+mod->dirs+16),size=rd32(base+mod->dirs+20);
    if (!rva || !r_in_image(mod,rva,size) || size<16) return 0;
    uint64_t root=base+rva;
    uint32_t offset=0;
    for (unsigned level=0;level<3;level++) {
        if (offset>size-16) return 0;
        uint64_t table=root+offset;
        unsigned first=rd16(table+12),count=rd16(table+14);
        if ((first+count)*8>size-offset-16) return 0;
        unsigned i=0;
        for (;i<count;i++) {
            uint64_t item=table+16+8*(first+i);
            if (level<2 && rd32(item)!=(level?id:type)) continue;
            unsigned next=rd32(item+4);
            if ((next>>31)!=(level!=2)) return 0;
            offset=next&0x7fffffff;
            break;
        }
        if (i==count) return 0;
    }
    if (offset>size-16) return 0;
    uint32_t data=rd32(root+offset);
    *bytes=rd32(root+offset+4);
    return *bytes && r_in_image(mod,data,*bytes)?base+data:0;
}

W_API(user32, LoadIconA) {
    RModule *mod=r_owner(M,A(0));
    if (!mod || mod->spec->base!=A(0) || A(1)>65535) FAIL(1814,0);
    uint32_t size=0;
    uint64_t group=resource(mod,14,D(1),&size);
    if (!group || size<6 || rd16(group)!=0 || rd16(group+2)!=1 ||
        rd16(group+4)>(size-6)/14) FAIL(1814,0);
    unsigned best=UINT_MAX;
    uint64_t item=0;
    for (unsigned i=0;i<rd16(group+4);i++) {
        uint64_t p=group+6+14*i;
        unsigned w=rd8(p)?rd8(p):256,h=rd8(p+1)?rd8(p+1):256;
        unsigned delta=abs((int)w-32)+abs((int)h-32);
        if (delta<best) { best=delta; item=p; }
    }
    if (!item) FAIL(1814,0);
    uint64_t image=resource(mod,3,rd16(item+12),&size);
    if (!image || size!=rd32(item+8)) FAIL(1814,0);
    w_trace(M,"ICON id=%u index=%u bytes=%u",D(1),rd16(item+12),size);
    RET(image);
}
W_API(user32, LoadIconW) { w_user32_LoadIconA(c); }
W_API(kernel32, MulDiv) {
    int64_t product=(int64_t)S(0)*S(1),den=S(2);
    if (!den) RET(UINT32_MAX);
    int64_t result=(llabs(product)+llabs(den)/2)/llabs(den);
    if ((product<0)!=(den<0)) result=-result;
    RET(result<INT32_MIN || result>INT32_MAX?UINT32_MAX:(uint32_t)result);
}
