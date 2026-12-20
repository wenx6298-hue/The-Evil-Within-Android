#include <d3d11.h>
#include "bridge.h"

static_assert(sizeof(GfxCall)==464 && offsetof(GfxCall,result)==152 && offsetof(GfxCall,error)==160);
extern "C" int check_slots() {
    int bad=0;
    auto slot=[&](auto fn,size_t index) {
        uintptr_t parts[2];
        static_assert(sizeof(fn)==sizeof parts);
        __builtin_memcpy(parts,&fn,sizeof parts);
        bad |= parts[0]!=index*sizeof(void*) || parts[1]!=1;
    };
#include "slot_checks.inc"
    return bad;
}
