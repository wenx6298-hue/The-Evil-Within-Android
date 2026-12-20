// The CRT builds byte classification tables through these Unicode APIs.
// Deduplicated 256-code-unit pages are produced by Win32 at build time.
#include "win.h"
#include "nls.inc"

static uint16_t lookup(const uint16_t *table, uint16_t code) {
    return w_table[table[code>>8]][code&255];
}
static bool units(CPU *c, uint64_t addr, int count, size_t *n) {
    const WCHAR16 *s;
    if (count>0) { *n=count; return w_ptr(c,addr,2ull*count,false); }
    if (count!=-1 || !w_wide(c,addr,&s,n)) return false;
    ++*n; return true;
}

W_API(kernel32, GetStringTypeW) {
    const uint16_t *type=D(0)==1?w_c1:D(0)==2?w_c2:D(0)==4?w_c3:NULL;
    size_t n;
    if (!type || !units(c,A(1),S(2),&n) || A(1)==A(3) || !w_ptr(c,A(3),2*n,true))
        FAIL(87,0);
    const WCHAR16 *src=PTR(1);
    WCHAR16 *dst=PTR(3);
    for (size_t i=0;i<n;i++) dst[i]=lookup(type,src[i]);
    RET(1);
}
static bool locale_ok(CPU *c,uint64_t addr) {
    char locale[96];
    return !addr || (w_string(c,addr,true,locale,sizeof(locale)) &&
        (!*locale || !strcasecmp(locale,"en-US") || !strcasecmp(locale,"en")));
}
W_API(kernel32, IsValidLocaleName) { RET(A(0) && locale_ok(c,A(0))); }
W_API(kernel32, LCMapStringEx) {
    size_t n;
    const uint16_t *table=D(1)==256?w_lower:D(1)==512?w_upper:NULL;
    if (!table) FAIL(1004,0);
    if (!locale_ok(c,A(0)) || !units(c,A(2),S(3),&n) || S(5)<0 || A(6) || A(7) || A(8))
        FAIL(87,0);
    const WCHAR16 *src=PTR(2);
    WCHAR16 *dst=PTR(4);
    if (D(5) && n>D(5)) FAIL(122,0);
    if (!w_ptr(c,A(4),D(5)?n*2:0,true)) FAIL(87,0);
    for (size_t i=0;i<n;i++)
        if (src[i]>=0xd800 && src[i]<0xe000) FAIL(1113,0);
    if (D(5)) {
        for (size_t i=0;i<n;i++) dst[i]=src[i]+lookup(table,src[i]);
    }
    RET(n);
}
