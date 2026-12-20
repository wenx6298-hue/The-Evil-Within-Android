// Win64 strings use 16-bit code units even though Bionic uses 32-bit wchar_t.
#include "win.h"
#include <ctype.h>

static const uint16_t high[32]={
    0x20ac,0x81,0x201a,0x192,0x201e,0x2026,0x2020,0x2021,
    0x2c6,0x2030,0x160,0x2039,0x152,0x8d,0x17d,0x8f,
    0x90,0x2018,0x2019,0x201c,0x201d,0x2022,0x2013,0x2014,
    0x2dc,0x2122,0x161,0x203a,0x153,0x9d,0x17e,0x178
};

static bool string_length(CPU *c, uint64_t p, unsigned unit, size_t *n) {
    if (!p || (p&(unit-1))) return false;
    size_t i=0;
    while (i<1048576) {
        size_t chunk=(M->page-(p&(M->page-1)))/unit;
        while (chunk>1 && !w_ptr(c,p,unit*chunk,false)) chunk>>=1;
        if (!w_ptr(c,p,chunk*unit,false)) return false;
        for (size_t k=0;k<chunk;k++,p+=unit,i++) {
            if (!(unit==1?rd8(p):rd16(p))) { *n=i; return true; }
        }
    }
    return false;
}
bool w_ansi(CPU *c, uint64_t p, const char **s, size_t *n) {
    *s=(const char *)p; return string_length(c,p,1,n);
}
bool w_wide(CPU *c, uint64_t p, const WCHAR16 **s, size_t *n) {
    *s=(const WCHAR16 *)p; return string_length(c,p,2,n);
}

static size_t decode(const char *s, size_t n, WCHAR16 *out, size_t cap, unsigned cp, bool strict) {
    size_t used=0;
    for (size_t i=0;i<n;i++) {
        unsigned v=(uint8_t)s[i];
        if (cp==65001 && v>=128) {
            unsigned need=v>=0xc2&&v<=0xdf?1:v>=0xe0&&v<=0xef?2:v>=0xf0&&v<=0xf4?3:0;
            bool bad=!need || i+need>=n;
            v&=(1u<<(6-need))-1;
            for (unsigned j=0;!bad && j<need;j++) {
                uint8_t b=s[i+1+j];
                if ((b&192)!=128) bad=true;
                v=(v<<6)|(b&63);
            }
            if (bad || (need==2 && v<2048) || (need==3 && v<65536) ||
                (v>=0xd800 && v<=0xdfff) || v>0x10ffff) {
                if (strict) return SIZE_MAX;
                v=0xfffd;
            } else i+=need;
        } else if (v>=128 && v<160) v=high[v-128];
        if (v>65535) {
            v-=65536;
            if (out && used<cap) out[used]=0xd800+(v>>10);
            used++;
            v=0xdc00+(v&1023);
        }
        if (out && used<cap) out[used]=v;
        used++;
    }
    return used;
}
static size_t encode(const WCHAR16 *s, size_t n, char *out, size_t cap, unsigned cp,
                     bool strict, char replacement, bool *sub) {
    size_t used=0;
    for (size_t i=0;i<n;i++) {
        unsigned v=s[i];
        if (v>=0xd800 && v<=0xdfff) {
            if (v<0xdc00 && i+1<n && s[i+1]>=0xdc00 && s[i+1]<0xe000)
                v=0x10000+((v-0xd800)<<10)+s[++i]-0xdc00;
            else if (strict) return SIZE_MAX;
            else v=0xfffd;
        }
        if (cp!=65001) {
            if (v>=256 || (v>=128 && v<160)) {
                unsigned j=0;
                while (j<32 && v!=high[j]) j++;
                if (j==32) { v=(uint8_t)replacement; if (sub) *sub=true; }
                else v=128+j;
            }
            if (out && used<cap) out[used]=v;
            used++;
        } else {
            unsigned k=v<128?0:v<2048?1:v<65536?2:3;
            if (out && used<cap) out[used]=k?((0xffu<<(7-k))|(v>>(6*k))):v;
            used++;
            while (k) {
                k--;
                if (out && used<cap) out[used]=0x80|((v>>(6*k))&63);
                used++;
            }
        }
    }
    return used;
}
size_t w_to16(const char *s, WCHAR16 *out, size_t size) {
    size_t n=decode(s,strlen(s),out,size,65001,false);
    if (size) out[n<size?n:size-1]=0;
    return n;
}
size_t w_to8(const WCHAR16 *s, char *out, size_t size) {
    size_t length=0;
    while (s[length]) length++;
    size_t n=encode(s,length,out,size,65001,false,'?',NULL);
    if (size) out[n<size?n:size-1]=0;
    return n;
}
bool w_string(CPU *c, uint64_t p, bool wide, char *out, size_t size) {
    size_t n;
    if (!size || !string_length(c,p,wide?2:1,&n) || n>=size) return false;
    if (wide) return w_to8((const WCHAR16 *)p,out,size)<size;
    bool ascii=true;
    for (size_t i=0;i<n;i++) if (rd8(p+i)>127) { ascii=false; break; }
    if (ascii) { memcpy(out,(const void *)p,n+1); return true; }
    WCHAR16 *tmp=malloc((n+1)*2);
    if (!tmp) return false;
    decode((const char *)p,n+1,tmp,n+1,W->codepage,false);
    bool ok=w_to8(tmp,out,size)<size;
    free(tmp); return ok;
}
static unsigned page_id(CPU *c) {
    return D(0)==0 || D(0)==1 || D(0)==3?W->codepage:D(0);
}
W_API(kernel32, GetACP) { RET(W->codepage); }
W_API(kernel32, GetOEMCP) { RET(W->codepage); }
W_API(kernel32, AreFileApisANSI) { RET(1); }
W_API(kernel32, IsValidCodePage) { RET(D(0)==1252 || D(0)==65001); }
W_API(kernel32, GetCPInfo) {
    unsigned cp=page_id(c);
    if ((cp!=1252 && cp!=65001) || !w_ptr(c,A(1),20,true)) FAIL(87,0);
    memset(PTR(1),0,20); wr32(A(1),cp==65001?4:1); wr8(A(1)+4,'?'); RET(1);
}
W_API(kernel32, MultiByteToWideChar) {
    unsigned cp=page_id(c);
    size_t n=0;
    if ((cp!=1252 && cp!=65001) || S(3)<-1 || !S(3) || S(5)<0) FAIL(87,0);
    if (S(3)==-1) {
        if (!string_length(c,A(2),1,&n)) FAIL(87,0);
        n++;
    } else n=D(3);
    if (!w_ptr(c,A(2),n,false) || !w_ptr(c,A(4),2ull*D(5),true)) FAIL(87,0);
    size_t need=decode(PTR(2),n,PTR(4),D(5),cp,D(1)&8);
    if (need==SIZE_MAX) FAIL(1113,0);
    if (D(5) && D(5)<need) FAIL(122,0);
    RET(need);
}
W_API(kernel32, WideCharToMultiByte) {
    unsigned cp=page_id(c);
    size_t n=0;
    if ((cp!=1252 && cp!=65001) || S(3)<-1 || !S(3) || S(5)<0 ||
        (cp==65001 && (A(6)||A(7)))) FAIL(87,0);
    if (S(3)==-1) {
        if (!string_length(c,A(2),2,&n)) FAIL(87,0);
        n++;
    } else n=D(3);
    if (!w_ptr(c,A(2),2*n,false) || !w_ptr(c,A(4),D(5),true) ||
        (A(6) && !w_ptr(c,A(6),1,false)) || (A(7) && !w_ptr(c,A(7),4,true))) FAIL(87,0);
    bool sub=false;
    size_t need=encode(PTR(2),n,PTR(4),D(5),cp,D(1)&128,A(6)?rd8(A(6)):'?',&sub);
    if (need==SIZE_MAX) FAIL(1113,0);
    if (D(5) && D(5)<need) FAIL(122,0);
    if (A(7)) wr32(A(7),sub);
    RET(need);
}
W_API(kernel32, GetUserDefaultLocaleName) {
    if (S(1)<6 || !w_ptr(c,A(0),12,true)) FAIL(122,0);
    w_to16("en-US",PTR(0),6); RET(6);
}
W_API(kernel32, GetUserDefaultUILanguage) { RET(0x409); }
W_API(kernel32, lstrcmpA) { RET((int32_t)strcmp(PTR(0),PTR(1))); }
W_API(kernel32, lstrcmpiA) { RET((int32_t)strcasecmp(PTR(0),PTR(1))); }
W_API(kernel32, lstrcmpW) {
    const uint16_t *a=PTR(0), *b=PTR(1);
    while (*a && *a==*b) { a++; b++; }
    RET((int)*a-(int)*b);
}
W_API(kernel32, lstrcpyA) {
    const char *src; size_t n;
    if (!w_ansi(c,A(1),&src,&n) || !w_ptr(c,A(0),n+1,true)) FAIL(87,0);
    memmove(PTR(0),src,n+1); RET(A(0));
}
W_API(kernel32, lstrcpynA) {
    const char *src; size_t n;
    if (S(2)<=0 || !w_ansi(c,A(1),&src,&n)) FAIL(87,0);
    if (n>=D(2)) n=D(2)-1;
    if (!w_ptr(c,A(0),n+1,true)) FAIL(87,0);
    memmove(PTR(0),src,n); wr8(A(0)+n,0); RET(A(0));
}
