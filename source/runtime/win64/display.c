// One Android display. No system mode changes, WGL context or gamma LUT.
#include "win.h"
#include "bridge.h"

static const char primary[]="\\\\.\\DISPLAY1";
static bool display(CPU *c,uint64_t p) {
    char name[64];
    return W->has_display && W->width>0 && W->height>0 &&
           (!p || (w_string(c,p,false,name,sizeof name) && !strcasecmp(name,primary)));
}
static void enumerate(CPU *c,unsigned flags) {
    unsigned i=D(1);
    uint64_t d=A(2);
    if (flags&~6u || !display(c,A(0)) || !w_ptr(c,d,156,true) || rd16(d+36)!=156) FAIL(87,0);
    if (i && i!=UINT32_MAX && i!=UINT32_MAX-1) FAIL(259,0);
    unsigned hz=(unsigned)(W->hz+0.5f);
    memset((void *)d,0,156);
    memcpy((void *)d,primary,sizeof primary);
    wr16(d+32,0x401); wr16(d+36,156);
    wr32(d+40,0x7c0020); // position, depth, width, height, flags, frequency
    wr32(d+104,32); wr32(d+108,W->width); wr32(d+112,W->height); wr32(d+120,hz);
    w_trace(M,"DISPLAY index=%d width=%d height=%d bpp=32 hz=%u",S(1),W->width,W->height,hz);
    RET(1);
}
W_API(user32, EnumDisplaySettingsA) { enumerate(c,0); }
W_API(user32, EnumDisplaySettingsExA) { enumerate(c,D(3)); }
static void change(CPU *c,uint64_t name,uint64_t mode,unsigned flags) {
    if (!display(c,name)) RET((uint32_t)-5);
    if (flags&~6u) RET((uint32_t)-4);
    if (!mode) RET(0); // restore default, no system override was made
    if (!w_ptr(c,mode,156,false) || rd16(mode+36)!=156) RET((uint32_t)-5);
    unsigned fields=rd32(mode+40),hz=rd32(mode+120);
    bool match=!(fields&~0x7c0020u) &&
        (!(fields&0x20) || !rd64(mode+44)) &&
        (!(fields&0x40000) || rd32(mode+104)==32) &&
        (!(fields&0x80000) || rd32(mode+108)==(unsigned)W->width) &&
        (!(fields&0x100000) || rd32(mode+112)==(unsigned)W->height) &&
        (!(fields&0x200000) || !rd32(mode+116)) &&
        (!(fields&0x400000) || hz<=1 || hz==(unsigned)(W->hz+0.5f));
    w_trace(M,"MODE width=%u height=%u fields=%#x flags=%#x match=%d",
            rd32(mode+108),rd32(mode+112),fields,flags,match);
    RET(match?0:(uint32_t)-2); // DISP_CHANGE_BADMODE
}
W_API(user32, ChangeDisplaySettingsA) { change(c,0,A(0),D(1)); }
W_API(user32, ChangeDisplaySettingsExA) {
    if (A(2) || A(4)) RET((uint32_t)-5);
    change(c,A(0),A(1),D(3));
}
W_API(gdi32, GetDeviceGammaRamp) {
    if (!w_valid_dc(c,A(0))) FAIL(6,0);
    w_trace(M,"DISPLAY gamma ramp unavailable");
    FAIL(50,0);
}
W_API(gdi32, ChoosePixelFormat) {
    if (!w_valid_dc(c,A(0)) || !w_ptr(c,A(1),40,false) || rd16(A(1))!=40) FAIL(87,0);
    uint32_t flags=rd32(A(1)+4);
    // Pick the closest available window format. DescribePixelFormat reports
    // only the actual capabilities (including the absence of WGL).
    if (!W->has_display || (flags&0xa) || rd8(A(1)+8) ||
        W->pixel_format!=WINDOW_FORMAT_RGBA_8888) {
        w_trace(M,"PIXELFORMAT flags=%#x WGL=unavailable error=2000",flags);
        FAIL(2000,0);
    }
    w_trace(M,"PIXELFORMAT requested=%#x closest=1 flags=5 RGBA8888 WGL=0",flags);
    RET(1);
}
W_API(gdi32, DescribePixelFormat) {
    if (!w_valid_dc(c,A(0))) FAIL(6,0);
    if (!W->has_display || W->pixel_format!=WINDOW_FORMAT_RGBA_8888) FAIL(2000,0);
    if (!A(3)) RET(1);
    if (D(1)!=1 || D(2)<40 || !w_ptr(c,A(3),40,true)) FAIL(2000,0);
    const uint8_t desc[40]={40,0,1,0,5,0,0,0,0,32,8,0,8,8,8,16,8,24};
    memcpy(PTR(3),desc,sizeof desc); RET(1);
}
W_API(gdi32, SetPixelFormat) {
    uint64_t h=w_dc_window(c,A(0));
    if (!w_main_window(c,h) || D(1)!=1 || !W->has_display ||
        W->pixel_format!=WINDOW_FORMAT_RGBA_8888) FAIL(2000,0);
    // Commit the already matching Surface format exactly once for this
    // top-level window. The console and its child DCs cannot be substituted.
    if (!gfx_bind_window(W->graphics,h)) FAIL(2000,0);
    LOCK(W);
    W->input_hwnd=h; W->input_tid=T->tid;
    W->cursor_x=W->width/2; W->cursor_y=W->height/2;
    UNLOCK(W);
    w_trace(M,"PIXELFORMAT bound hwnd=%#lx dc=%#lx format=%d",h,A(0),W->pixel_format);
    RET(1);
}
W_API(gdi32, SetDeviceGammaRamp) {
    if (!w_valid_dc(c,A(0))) FAIL(6,0);
    w_trace(M,"DISPLAY gamma write unavailable");
    FAIL(50,0);
}
