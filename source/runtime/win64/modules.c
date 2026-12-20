#include "win.h"
#include <ctype.h>
#define LIB_BASE UINT64_C(0x7fe000000000)
static const char exe[]="C:\\game\\EvilWithin.exe";

void w_modules(WinProcess *p) {
    for (unsigned i=0;i<LEN(p->libs);i++) p->libs[i]=(Library){0};
    p->library_count=0;
    unsigned count=0;
    RHostBinding *host=calloc(R_MAX_HOST,sizeof *host);
    if (!host) return;
    extern void w_libraries(WinProcess *, RHostBinding *, unsigned *);
    w_libraries(p,host,&count);
    for (unsigned j=0;j<count;j++) {
        unsigned i=0;
        for (;i<p->library_count;i++)
            if (!strcasecmp(p->libs[i].name,host[j].library)) break;
        if (i==p->library_count && i<MAX_LIBS)
            p->libs[p->library_count++]=(Library){host[j].library,0,true};
    }
    free(host);
}

static const char *library(WinProcess *p, uint64_t token) {
    if (token==R_EXE_LO) return "EvilWithin.exe";
    uint64_t i=(token-LIB_BASE)>>16;
    return !(token&65535) && i<p->library_count?p->libs[i].name:NULL;
}

static uint64_t lookup(WinProcess *p, char *name, bool add) {
    if (!name) return R_EXE_LO;
    char *tail=name;
    for (char *s=name;*s;++s) if (*s=='\\' || *s=='/') tail=s+1;
    if (!strcasecmp(tail,"EvilWithin.exe")) return R_EXE_LO;
    if (!strchr(tail,'.') && strlen(name)<1000) strcat(tail,".dll");
    LOCK(p);
    for (unsigned i=0;i<p->library_count;i++) {
        if (!strcasecmp(tail,p->libs[i].name)) {
            if (add) p->libs[i].refs++;
            UNLOCK(p);
            return LIB_BASE+65536*i;
        }
    }
    UNLOCK(p);
    return 0;
}
static void load(CPU *c, bool wide, bool add, bool ex) {
    char buf[1024], original[1024];
    if ((add && !A(0)) || (A(0) && !w_string(c,A(0),wide,buf,sizeof buf))) FAIL(87,0);
    snprintf(original,sizeof original,"%s",A(0)?buf:"<main>");
    uint64_t result=lookup(W,A(0)?buf:NULL,add);
    if (ex && (A(1) || (D(2)&0x63))) result=0; // no load-as-data or DONT_RESOLVE
    w_trace(M,"LATE op=%s dll=%s flags=%#x value=%#lx rip=%#lx",M->loader->host[M->active_token].symbol,
            original,ex?D(2):0,result,SITE);
    W->late++;
    if (!result) FAIL(126,0);
    RET(result);
}
W_API(kernel32, LoadLibraryA) { load(c,false,true,false); }
W_API(kernel32, LoadLibraryW) { load(c,true,true,false); }
W_API(kernel32, LoadLibraryExA) { load(c,false,true,true); }
W_API(kernel32, LoadLibraryExW) { load(c,true,true,true); }
W_API(kernel32, GetModuleHandleA) { load(c,false,false,false); }
W_API(kernel32, GetModuleHandleW) { load(c,true,false,false); }
static void handle_ex(CPU *c, bool wide) {
    uint64_t module=0;
    char buf[1024];
    if (!w_ptr(c,A(2),8,true) || (D(0)&~7) || (D(0)&3)==3) FAIL(87,0);
    if (D(0)&4) {
        RModule *owner=r_owner(M,A(1));
        if (owner) module=owner->spec->base;
        else if (A(1)>=R_HOST_BASE && (A(1)-R_HOST_BASE)/16<M->loader->host_count) {
            snprintf(buf,sizeof buf,"%s",M->loader->host[(A(1)-R_HOST_BASE)/16].library);
            module=lookup(W,buf,!(D(0)&2));
        }
        w_trace(M,"LATE op=GetModuleHandleEx address=%#lx value=%#lx rip=%#lx",A(1),module,SITE);
    } else {
        if (A(1) && !w_string(c,A(1),wide,buf,sizeof buf)) FAIL(87,0);
        module=lookup(W,A(1)?buf:NULL,!(D(0)&2));
        w_trace(M,"LATE op=GetModuleHandleEx dll=%s value=%#lx rip=%#lx",A(1)?buf:"<main>",module,SITE);
    }
    W->late++;
    wr64(A(2),module);
    if (!module) FAIL(126,0);
    RET(1);
}
W_API(kernel32, GetModuleHandleExW) { handle_ex(c,true); }
W_API(kernel32, GetModuleHandleExA) { handle_ex(c,false); }
W_API(kernel32, FreeLibrary) {
    const char *name=library(W,A(0));
    if (!name || A(0)==R_EXE_LO) FAIL(6,0);
    LOCK(W);
    Library *l=&W->libs[(A(0)-LIB_BASE)>>16];
    if (l->refs) l->refs--;
    else if (!l->pinned) { UNLOCK(W); FAIL(6,0); }
    UNLOCK(W);
    RET(1);
}
W_API(kernel32, GetProcAddress) {
    const char *lib=library(W,A(0));
    char name[512];
    if (A(1)<65536) snprintf(name,sizeof name,"#%u",D(1));
    else if (!w_string(c,A(1),false,name,sizeof name)) FAIL(87,0);
    uint64_t result=0;
    if (lib && A(0)==R_EXE_LO) {
        result=r_export(&M->loader->modules[0],A(1)<65536?NULL:name,D(1));
    } else if (lib) {
        for (unsigned i=0;i<M->loader->host_count;i++) {
            RHostBinding *b=&M->loader->host[i];
            if (!strcasecmp(b->library,lib) && !strcmp(name,b->symbol) && b->fn!=w_unimplemented) {
                result=R_HOST_BASE+16*i;
                break;
            }
        }
    }
    w_trace(M,"LATE op=GetProcAddress dll=%s module=%#lx export=%s value=%#lx rip=%#lx",
            lib?lib:"<invalid>",A(0),name,result,SITE);
    W->late++;
    if (!result) FAIL(lib?127:126,0);
    RET(result);
}
static void filename(CPU *c, bool wide) {
    char path[300];
    const char *lib=library(W,A(0));
    if (!A(0) || A(0)==R_EXE_LO) strcpy(path,exe);
    else if (lib) snprintf(path,sizeof path,"C:\\Windows\\System32\\%s",lib);
    else FAIL(6,0);
    unsigned n=D(2), len=strlen(path);
    if (!n || !w_ptr(c,A(1),(wide?2ull:1ull)*(len<n?len+1:n),true)) FAIL(122,0);
    if (wide) w_to16(path,PTR(1),n);
    else { size_t count=len<n?len:n-1; memcpy(PTR(1),path,count); wr8(A(1)+count,0); }
    if (n<=len) FAIL(122,n);
    RET(len);
}
W_API(kernel32, GetModuleFileNameA) { filename(c,false); }
W_API(kernel32, GetModuleFileNameW) { filename(c,true); }
W_API(kernel32, GetEnvironmentStringsW) {
    static const char *const env[]={"SystemRoot=C:\\Windows","WINDIR=C:\\Windows","TEMP=C:\\user\\temp",
        "USERNAME=user","COMPUTERNAME=ANDROID","TMP=C:\\user\\temp","USERPROFILE=C:\\user","APPDATA=C:\\user\\AppData\\Roaming",
        "LOCALAPPDATA=C:\\user\\AppData\\Local","PATH=C:\\game;C:\\Windows\\System32"};
    WCHAR16 *p=w_alloc(W,w_heap(W),8,2048);
    if (!p) FAIL(8,0);
    size_t n=0;
    for (unsigned i=0;i<LEN(env);i++) n+=w_to16(env[i],p+n,1024-n)+1;
    RET(p);
}
W_API(kernel32, FreeEnvironmentStringsW) { RET(w_free(W,w_heap(W),PTR(0))); }
W_API(kernel32, GetEnvironmentVariableA) {
    char key[128];
    if (!w_string(c,A(0),false,key,sizeof key)) FAIL(87,0);
    const char *v=NULL;
    if (!strcasecmp(key,"TEMP") || !strcasecmp(key,"TMP")) v="C:\\user\\temp";
    if (!strcasecmp(key,"SystemRoot") || !strcasecmp(key,"WINDIR")) v="C:\\Windows";
    if (!strcasecmp(key,"USERNAME")) v="user";
    if (!strcasecmp(key,"COMPUTERNAME")) v="ANDROID";
    if (!strcasecmp(key,"USERPROFILE")) v="C:\\user";
    if (!strcasecmp(key,"APPDATA")) v="C:\\user\\AppData\\Roaming";
    if (!strcasecmp(key,"LOCALAPPDATA")) v="C:\\user\\AppData\\Local";
    if (!strcasecmp(key,"PATH")) v="C:\\game;C:\\Windows\\System32";
    if (!v) FAIL(203,0);
    size_t len=strlen(v);
    if (D(2)<=len) RET(len+1);
    if (!w_ptr(c,A(1),len+1,true)) FAIL(87,0);
    memcpy(PTR(1),v,len+1); RET(len);
}
