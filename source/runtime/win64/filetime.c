// Conversion between FILETIME (100 ns since 1601) and Bionic's 64-bit clock.
// Keep sub-second precision when applying the local offset.
#include "win.h"
#include <time.h>
#define TICKS INT64_C(10000000)
#define EPOCH INT64_C(11644473600)

static bool decode(CPU *c,struct tm *tm,uint64_t *ticks) {
    if (!w_ptr(c,A(0),8,false)) return false;
    *ticks=rd64(A(0));
    if (*ticks>INT64_MAX) return false;
    time_t sec=(int64_t)*ticks/TICKS-EPOCH;
    return gmtime_r(&sec,tm)!=NULL;
}
W_API(kernel32, FileTimeToLocalFileTime) {
    struct tm tm;
    time_t now=time(NULL);
    if (!w_ptr(c,A(0),8,false) || !w_ptr(c,A(1),8,true) || !localtime_r(&now,&tm)) FAIL(87,0);
    uint64_t ft=rd64(A(0));
    int64_t result;
    if (ft>INT64_MAX || __builtin_add_overflow((int64_t)ft,tm.tm_gmtoff*TICKS,&result) || result<0)
        FAIL(87,0);
    wr64(A(1),result); RET(1);
}
W_API(kernel32, FileTimeToSystemTime) {
    struct tm tm; uint64_t ft;
    if (!decode(c,&tm,&ft) || !w_ptr(c,A(1),16,true)) FAIL(87,0);
    uint16_t fields[]={tm.tm_year+1900,tm.tm_mon+1,tm.tm_wday,tm.tm_mday,
                       tm.tm_hour,tm.tm_min,tm.tm_sec,ft%TICKS/10000};
    memcpy(PTR(1),fields,sizeof fields); RET(1);
}
static bool utc_seconds(const uint16_t f[8],time_t *sec) {
    if (f[0]<1601 || f[0]>30827 || f[7]>=1000) return false;
    struct tm tm={.tm_year=f[0]-1900,.tm_mon=f[1]-1,.tm_mday=f[3],
                  .tm_hour=f[4],.tm_min=f[5],.tm_sec=f[6]};
    *sec=timegm(&tm);
    return tm.tm_year+1900==f[0] && tm.tm_mon+1==f[1] && tm.tm_mday==f[3] &&
           tm.tm_hour==f[4] && tm.tm_min==f[5] && tm.tm_sec==f[6];
}
W_API(kernel32, SystemTimeToFileTime) {
    uint16_t f[8]; time_t sec;
    if (!w_ptr(c,A(0),sizeof f,false) || !w_ptr(c,A(1),8,true)) FAIL(87,0);
    memcpy(f,PTR(0),sizeof f);
    if (!utc_seconds(f,&sec)) FAIL(87,0);
    wr64(A(1),(sec+EPOCH)*TICKS+f[7]*10000); RET(1);
}
W_API(kernel32, SystemTimeToTzSpecificLocalTime) {
    uint16_t f[8]; time_t sec; struct tm tm;
    if (!w_ptr(c,A(1),16,false) || !w_ptr(c,A(2),16,true)) FAIL(87,0);
    memcpy(f,PTR(1),16);
    if (!utc_seconds(f,&sec)) FAIL(87,0);
    if (!A(0)) {
        if (!localtime_r(&sec,&tm)) FAIL(87,0);
    } else {
        if (!w_ptr(c,A(0),172,false)) FAIL(87,0);
        if (rd16(A(0)+70) || rd16(A(0)+154)) FAIL(50,0);
        sec-=(int64_t)(int32_t)rd32(A(0))*60;
        if (!gmtime_r(&sec,&tm)) FAIL(87,0);
    }
    if (tm.tm_year+1900<1601 || tm.tm_year+1900>30827) FAIL(87,0);
    uint16_t fields[]={tm.tm_year+1900,tm.tm_mon+1,tm.tm_wday,tm.tm_mday,
                       tm.tm_hour,tm.tm_min,tm.tm_sec,f[7]};
    memcpy(PTR(2),fields,16); RET(1);
}
W_API(kernel32, FileTimeToDosDateTime) {
    struct tm tm; uint64_t ft;
    if (!decode(c,&tm,&ft) || !w_ptr(c,A(1),2,true) || !w_ptr(c,A(2),2,true) ||
        tm.tm_year<80 || tm.tm_year>207) FAIL(87,0);
    wr16(A(1),((tm.tm_year-80)<<9)|((tm.tm_mon+1)<<5)|tm.tm_mday);
    wr16(A(2),(tm.tm_hour<<11)|(tm.tm_min<<5)|(tm.tm_sec>>1)); RET(1);
}

// Support fixed-offset zones for this guest year. Do not publish fabricated
// transition rules when Bionic reports seasonal offsets.
W_API(kernel32, GetTimeZoneInformation) {
    time_t now=time(NULL);
    struct tm local;
    if (!w_ptr(c,A(0),172,true) || !localtime_r(&now,&local)) FAIL(87,UINT32_MAX);
    for (int i=0;i<12;i++) {
        struct tm sample={.tm_year=local.tm_year,.tm_mon=i,.tm_mday=15,.tm_hour=12,.tm_isdst=-1};
        if (mktime(&sample)==(time_t)-1 || sample.tm_isdst || sample.tm_gmtoff!=local.tm_gmtoff)
            FAIL(50,UINT32_MAX);
    }
    memset(PTR(0),0,172);
    wr32(A(0),-local.tm_gmtoff/60);
    if (local.tm_zone) w_to16(local.tm_zone,(WCHAR16 *)(A(0)+4),32);
    RET(0); // TIME_ZONE_ID_UNKNOWN (no daylight-saving transitions)
}
