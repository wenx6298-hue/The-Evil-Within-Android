// Physical key state belongs to this Activity only. Export the Win32
// layout captured on the build host, independent of Android's soft IME.
#include "win.h"
#include "keyboard.inc"

W_API(user32, GetKeyboardLayout) {
    uint32_t tid=D(0);
    if (tid && tid!=T->tid && tid!=W->main->win->tid) {
        LOCK(W);
        WinThread *t=W->workers;
        while (t && (t->tid!=tid || t->finished)) t=t->next;
        UNLOCK(W);
        if (!t) FAIL(1444,0);
    }
    RET(layout);
}
W_API(user32, VkKeyScanExA) {
    if (A(1)!=layout) RET(0xffff);
    RET((uint16_t)vk[(uint8_t)D(0)]);
}
W_API(user32, MapVirtualKeyA) {
    unsigned key=D(0),mode=D(1),ext=key>>8;
    if (mode>4 || (ext && ext!=0xe0 && ext!=0xe1)) RET(0);
    RET(mapping[mode+(ext==0xe1?10:ext?5:0)][key&255]);
}
W_API(user32, MapVirtualKeyExA) {
    if (A(2)!=layout) RET(0);
    w_user32_MapVirtualKeyA(c);
}
W_API(user32, GetKeyboardState) {
    if (!w_ptr(c,A(0),256,true)) FAIL(998,0);
    for (unsigned i=0;i<256;i++) ((uint8_t *)PTR(0))[i]=W->keys[i]&0x80;
    RET(1);
}
W_API(user32, GetKeyState) {
    if (D(0)>255) RET(0);
    RET((W->keys[D(0)]&0x80)<<8);
}
W_API(user32, GetAsyncKeyState) {
    if (D(0)>255) RET(0);
    unsigned s=atomic_fetch_and(&W->keys[D(0)],0x80);
    RET(((s&0x80)<<8)|(s&1));
}
static void translate_key(CPU *c,bool wide) {
    unsigned key=D(0);
    uint64_t state=A(2);
    unsigned flags=D(wide?5:4);
    if (key>255 || !w_ptr(c,state,256,false) || (wide && S(4)<1) ||
        !w_ptr(c,A(3),2,true) || (A(wide?6:5) && A(wide?6:5)!=layout)) FAIL(87,0);
    if ((D(1)&0x8000) && !(flags&2)) RET(0);
    unsigned mask=(rd8(state+16)>>7) | ((rd8(state+17)>>7)<<1) | ((rd8(state+18)>>7)<<2)
                 | ((rd8(state+20)&1)<<3) | ((rd8(state+144)&1)<<4);
    int ch=characters[mask][key];
    if (ch<0) w_stop(c,"dead key or multi-character mapping");
    if (!ch) RET(0);
    if (!wide && ch>127) w_stop(c,"non-ASCII translation");
    wr16(A(3),ch);
    RET(1);
}
W_API(user32, ToUnicodeEx) { translate_key(c,true); }
W_API(user32, ToAsciiEx) { translate_key(c,false); }
W_API(user32, GetKeyNameTextA) {
    if (S(2)<=0 || !w_ptr(c,A(1),D(2),true)) FAIL(87,0);
    unsigned scan=(D(0)>>16)&511;
    if (D(0)&0x2000000) scan=scan==0x36?0x2a:scan&255;
    const char *s=(const char *)key_names[scan];
    size_t n=strnlen(s,D(2)-1);
    memcpy(PTR(1),s,n); wr8(A(1)+n,0); RET(n);
}
