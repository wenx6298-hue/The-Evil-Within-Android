// Process-local registry and app-private CSIDL namespace. No native registry,
// entitlement or host desktop is exposed to the x64 guest.
#include "win.h"
#include <sys/stat.h>
#include <fcntl.h>
#include <arpa/inet.h>
#include <errno.h>

typedef struct Value {
    struct Value *next;
    char name[256];
    uint32_t type, size;
    uint8_t data[];
} Value;
struct Settings {
    Settings *next;
    char path[768];
    Value *values;
};
static void reg_open(CPU *c, bool create, bool ex) {
    char sub[512]="", path[768];
    uint64_t root=A(0),out=A(!ex?2:create?7:4),status=create && ex?A(8):0;
    if ((A(1) && !w_string(c,A(1),false,sub,sizeof sub)) ||
        !w_ptr(c,out,8,true) || (status && !w_ptr(c,status,4,true))) RET(87);
    LOCK(W);
    Obj *key=w_get_locked(W,root,REGKEY);
    const char *prefix=key?((Settings *)key->opaque)->path:
        D(0)==0x80000001u?"HKCU":D(0)==0x80000002u?"HKLM":
        D(0)==0x80000000u?"HKCR":NULL;
    if (!prefix || snprintf(path,sizeof path,"%s%s%s",prefix,*sub?"\\":"",sub)>=(int)sizeof path) {
        UNLOCK(W); RET(6);
    }
    Settings *s=W->registry;
    while (s && strcasecmp(path,s->path)) s=s->next;
    bool exists=s!=NULL;
    if (!s && (create || !*sub)) {
        if (strncmp(path,"HKCU",4) && create) { UNLOCK(W); RET(5); }
        s=calloc(1,sizeof *s);
        if (!s) { UNLOCK(W); RET(8); }
        strcpy(s->path,path); s->next=W->registry; W->registry=s;
    }
    Obj *o=s?w_obj(REGKEY):NULL;
    if (o) { o->opaque=s; o->writable=!strncmp(path,"HKCU",4); }
    uint64_t h=o?w_new_locked(W,o):0;
    UNLOCK(W);
    w_trace(M,"REG op=%s key=%s found=%d",create?"create":"open",path,exists);
    if (!h) { free(o); RET(s?8:2); }
    wr64(out,h);
    if (status) wr32(status,exists?2:1);
    RET(0);
}
W_API(advapi32, RegOpenKeyExA) { reg_open(c,false,true); }
W_API(advapi32, RegOpenKeyA) { reg_open(c,false,false); }
W_API(advapi32, RegCreateKeyExA) { reg_open(c,true,true); }
W_API(advapi32, RegCreateKeyA) { reg_open(c,true,false); }
W_API(advapi32, RegCloseKey) {
    if (D(0)>=0x80000000u && D(0)<=0x80000006u) RET(0);
    LOCK(W);
    Obj *o=w_get_locked(W,A(0),REGKEY);
    if (o) {
        W->handles[((A(0)&65535)>>2)-1].obj=NULL;
        w_put_locked(o);
    }
    UNLOCK(W); RET(o?0:6);
}
static void reg_value(CPU *c, int mode) {
    char name[256]="";
    if (A(1) && !w_string(c,A(1),false,name,sizeof name)) RET(87);
    if (mode==1 && (D(5)>1048576 || !w_ptr(c,A(4),D(5),false))) RET(87);
    if (!mode && ((A(3) && !w_ptr(c,A(3),4,true)) || (A(4) && !A(5)) ||
        (A(5) && (!w_ptr(c,A(5),4,true) || (A(4) && !w_ptr(c,A(4),rd32(A(5)),true)))))) RET(87);
    LOCK(W);
    Obj *o=w_get_locked(W,A(0),REGKEY);
    if (!o || (mode && !o->writable)) { UNLOCK(W); RET(o?5:6); }
    Value **slot=&((Settings *)o->opaque)->values;
    while (*slot && strcasecmp((*slot)->name,name)) slot=&(*slot)->next;
    Value *v=*slot;
    if (!v && mode!=1) { UNLOCK(W); RET(2); }
    unsigned result=0;
    if (mode==1) {
        Value *item=calloc(1,sizeof *item+D(5));
        if (!item) { UNLOCK(W); RET(8); }
        strcpy(item->name,name); item->size=D(5); item->type=D(3);
        if (item->size) memcpy(item->data,PTR(4),item->size);
        item->next=v?v->next:NULL; free(v); *slot=item;
    } else if (mode==2) {
        *slot=v->next; free(v);
    } else {
        if (A(3)) wr32(A(3),v->type);
        if (A(4)) {
            if (rd32(A(5))<v->size) result=234;
            else memcpy(PTR(4),v->data,v->size);
        }
        if (A(5)) wr32(A(5),v->size);
    }
    UNLOCK(W); RET(result);
}
W_API(advapi32, RegSetValueExA) { reg_value(c,1); }
W_API(advapi32, RegQueryValueExA) { reg_value(c,0); }
W_API(advapi32, RegDeleteValueA) { reg_value(c,2); }
void w_registry_close(WinProcess *p) {
    while (p->registry) {
        Settings *s=p->registry; p->registry=s->next;
        while (s->values) { Value *v=s->values; s->values=v->next; free(v); }
        free(s);
    }
}
W_API(shell32, SHGetFolderPathA) {
    const char *dir=NULL;
    switch (D(1)&255) {
    case 5: dir="Documents"; break;
    case 0x1a: dir="AppData\\Roaming"; break;
    case 0x1c: dir="AppData\\Local"; break;
    case 0x23: dir="ProgramData"; break;
    case 0x28: dir=""; break;
    default: FAIL(50,0x80070057u);
    }
    if (A(2) || D(3)>1 || !w_ptr(c,A(4),260,true)) RET(0x80070057u);
    char path[260], buf[256];
    snprintf(path,sizeof path,"C:\\user%s%s",*dir?"\\":"",dir); strcpy(buf,dir);
    int fd=dup(W->saves);
    char *save=NULL;
    for (char *s=strtok_r(buf,"\\",&save);s && fd>=0;s=strtok_r(NULL,"\\",&save)) {
        if (mkdirat(fd,s,0700) && errno!=EEXIST) { close(fd); RET(0x80070005u); }
        int sub=openat(fd,s,O_DIRECTORY|O_CLOEXEC|O_RDONLY|O_NOFOLLOW);
        close(fd); fd=sub;
    }
    if (fd<0) RET(0x80070005u);
    close(fd);
    strcpy(PTR(4),path);
    w_trace(M,"FOLDER csidl=%#x path=%s",D(1),path);
    RET(0);
}
W_API(shlwapi, PathFindFileNameA) {
    const char *s; size_t n;
    if (!w_ansi(c,A(0),&s,&n)) FAIL(87,0);
    const char *file=s;
    for (size_t i=0;i+1<n;i++) if (s[i]=='\\'||s[i]=='/'||s[i]==':') file=s+i+1;
    RET(file);
}
W_API(shlwapi, PathFindExtensionA) {
    const char *s; size_t n;
    if (!w_ansi(c,A(0),&s,&n)) FAIL(87,0);
    const char *ext=s+n;
    for (size_t i=0;i<n;i++) {
        if (s[i]=='.') ext=s+i;
        else if (s[i]=='\\'||s[i]==' ') ext=s+n;
    }
    RET(ext);
}
W_API(shlwapi, PathIsUNCA) { RET(A(0) && w_ptr(c,A(0),2,false) && rd16(A(0))==0x5c5c); }
W_API(shlwapi, PathRemoveFileSpecW) {
    const WCHAR16 *s; size_t n;
    if (!w_wide(c,A(0),&s,&n) || !w_ptr(c,A(0),2*(n+1),true)) FAIL(87,0);
    size_t orig=n;
    while (n && s[n-1]!='\\' && s[n-1]!='/') n--;
    if (n>1 && s[n-2]!=':') n--;
    if (n>=orig) RET(0);
    wr16(A(0)+n*2,0); RET(1);
}
void w_guid(char out[40], uint64_t p) {
    snprintf(out,40,"%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",rd32(p),rd16(p+4),
             rd16(p+6),rd8(p+8),rd8(p+9),rd8(p+10),rd8(p+11),rd8(p+12),rd8(p+13),rd8(p+14),rd8(p+15));
}
W_API(ole32, CoInitializeEx) {
    if (A(0) || (D(1)&~14u)) RET(0x80070057u);
    if (T->com_init && (D(1)&2)!=T->apartment) RET(0x80010106u);
    T->apartment=D(1)&2; RET(T->com_init++?1:0);
}
W_API(ole32, CoInitialize) { c->rdx=2; w_ole32_CoInitializeEx(c); }
W_API(ole32, CoUninitialize) { if (T->com_init) T->com_init--; }
W_API(ole32, CoCreateInstance) {
    if (!w_ptr(c,A(0),16,false) || !w_ptr(c,A(3),16,false) || !w_ptr(c,A(4),8,true)) RET(0x80004003u);
    char clsid[40],iid[40];
    w_guid(clsid,A(0)); w_guid(iid,A(3)); wr64(A(4),0);
    unsigned hr=!T->com_init?0x800401f0u:!(D(2)&1)?0x80040154u:
                A(1)?0x80040110u:w_audio_create(c,clsid,iid);
    if (hr!=0x80040154u) {
        w_trace(M,"COM CoCreateInstance CLSID=%s IID=%s context=%#x hr=%#x rip=%#lx",
                clsid,iid,D(2),hr,SITE);
        RET(hr);
    }
    w_trace(M,"[HLE_UNIMPL] ole32.dll!CoCreateInstance CLSID=%s IID=%s context=%#x hr=%#x",
            clsid,iid,D(2),hr); W->unimpl++;
    RET(hr);
}
W_API(ole32, CoTaskMemAlloc) { RET(w_alloc(W,w_heap(W),0,A(0))); }
W_API(ole32, CoTaskMemFree) {
    if (A(0) && !w_free(W,w_heap(W),PTR(0))) r_fault(c,SITE,"CoTaskMemFree ownership");
}
static uint64_t bstr(CPU *c, uint64_t ptr, uint32_t n) {
    if (n>INT32_MAX/2 || (ptr && !w_ptr(c,ptr,2ull*n,false))) return 0;
    uint64_t p=(uint64_t)w_alloc(W,w_heap(W),8,6+2ull*n);
    if (!p) return 0;
    wr32(p,n*2);
    if (ptr) memcpy((void *)(p+4),(const void *)ptr,n*2);
    return p+4;
}
W_API(oleaut32, ord2) {
    const WCHAR16 *s; size_t n;
    if (!A(0) || !w_wide(c,A(0),&s,&n)) RET(0);
    RET(bstr(c,A(0),n));
}
W_API(oleaut32, ord4) { RET(bstr(c,A(0),D(1))); }
W_API(oleaut32, ord6) {
    if (A(0) && !w_free(W,w_heap(W),(void *)(A(0)-4))) r_fault(c,SITE,"BSTR ownership");
}
W_API(oleaut32, ord7) { RET(A(0)?rd32(A(0)-4)/2:0); }
W_API(oleaut32, ord8) {
    if (!w_ptr(c,A(0),24,true)) r_fault(c,SITE,"VARIANT");
    wr16(A(0),0);
}
W_API(oleaut32, ord9) {
    if (!w_ptr(c,A(0),24,true)) RET(0x80070057u);
    unsigned type=rd16(A(0));
    if (type==8 && rd64(A(0)+8)) {
        if (!w_free(W,w_heap(W),(void *)(rd64(A(0)+8)-4))) RET(0x80070057u);
    } else if ((type&0x4000)==0 && (type==9 || type==13 || type>23)) RET(0x80020008u);
    wr16(A(0),0); RET(0);
}
W_API(xinput1_3, ord2) {
    if (D(0)>=4 || !w_ptr(c,A(1),16,true)) RET(87);
    LOCK(W);
    bool attached=!D(0) && W->pad_connected;
    if (attached) memcpy(PTR(1),W->pad_state,16);
    UNLOCK(W);
    RET(attached?0:1167);
}
W_API(xinput1_3, ord3) {
    if (D(0)>=4 || !w_ptr(c,A(1),4,false)) RET(87);
    LOCK(W); bool attached=!D(0) && W->pad_connected; UNLOCK(W);
    RET(attached?50:1167); // no vibration device exposed
}

// The guest has its own local account and desktop name. Neither identifies
// an online account or discloses the Windows owner's profile.
static void identity(CPU *c,const char *name,bool user) {
    uint32_t n=strlen(name)+1;
    if (!w_ptr(c,A(1),4,true)) FAIL(87,0);
    unsigned size=rd32(A(1));
    if (size<n) { wr32(A(1),n); FAIL(user?122:111,0); }
    if (!w_ptr(c,A(0),n,true)) FAIL(87,0);
    memcpy(PTR(0),name,n);
    wr32(A(1),user?n:n-1);
    RET(1);
}
W_API(advapi32, GetUserNameA) { identity(c,"user",true); }
W_API(kernel32, GetComputerNameA) { identity(c,"ANDROID",false); }

// Offline Winsock 1.1. Provide local address conversion and version negotiation
// without INTERNET, DNS, or host transport. Win64 WSADATA places the vendor
// pointer at +8 and the two inline strings at +16 and +273.
W_API(wsock32, ord115) {
    uint32_t version=D(0)&0xffff;
    if (!w_ptr(c,A(1),408,true)) RET(10014);
    if (version!=0x101 && version!=1) RET(10092);
    unsigned char *data=PTR(1);
    memset(data,0,408);
    wr32(A(1),version | (0x101u<<16));
    memcpy(data+16,"TEW1 offline IPv4",sizeof("TEW1 offline IPv4"));
    memcpy(data+273,"Loopback only",sizeof("Loopback only"));
    atomic_fetch_add(&W->winsock_refs,1);
    w_trace(M,"NETWORK WSAStartup version=%#x local_ipv4=1 transport=0",version);
    RET(0);
}
W_API(wsock32, ord116) {
    unsigned refs=atomic_load(&W->winsock_refs);
    while (refs && !atomic_compare_exchange_weak(&W->winsock_refs,&refs,refs-1)) {}
    if (!refs) FAIL(10093,UINT32_MAX);
    RET(0);
}
W_API(iphlpapi, GetAdaptersInfo) {
    // The isolated guest has no non-loopback adapters. The engine supplies
    // its own 127.0.0.1 entry on ERROR_NO_DATA.
    if (!w_ptr(c,A(1),4,true)) RET(87);
    wr32(A(1),0);
    w_trace(M,"NETWORK GetAdaptersInfo adapters=0 result=232");
    RET(232);
}
W_API(wsock32, ord10) {
    char ip[64];
    if (!w_string(c,A(0),false,ip,sizeof ip)) RET(INADDR_NONE);
    RET(inet_addr(ip));
}
W_API(wsock32, ord9) { RET(htons((uint16_t)D(0))); }
W_API(wsock32, ord15) { RET(ntohs((uint16_t)D(0))); }
W_API(ws2_32, ord14) { RET(ntohl(D(0))); }
W_API(wsock32, ord111) { RET(rd32(c->gsbase+0x68)); }
W_API(wsock32, ord23) {
    // socket() is denied by this offline app's network policy.
    FAIL(atomic_load(&W->winsock_refs)?10013:10093,INVALID);
}
W_API(wsock32, ord57) {
    static const char host[]="ANDROID";
    if (!atomic_load(&W->winsock_refs)) FAIL(10093,UINT32_MAX);
    if (S(1)<(int)sizeof host || !w_ptr(c,A(0),sizeof host,true)) FAIL(10014,UINT32_MAX);
    memcpy(PTR(0),host,sizeof host);
    RET(0);
}
