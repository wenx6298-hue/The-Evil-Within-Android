// D3DCompiler_43 late export. The Android host may only return bytecode
// from a byte-for-byte matching offline Windows compilation. No HLSL or CPU
// compiler runs on Android. Retail packages can also carry their own DXBC.
#include "win.h"
#include <fcntl.h>

typedef struct {
    const unsigned char *request, *dxbc;
    size_t request_size, dxbc_size;
} Shader;
#include "shader_cache.inc"

typedef struct {
    uint64_t table, methods[5];
    size_t size;
    atomic_uint refs;
    uint8_t bytes[];
} Blob;

static Blob *blob(CPU *c) {
    Blob *b=PTR(0);
    if (!w_ptr(c,A(0),sizeof *b,true) || b->table!=(uintptr_t)b->methods || !b->refs)
        w_stop(c,"invalid ID3DBlob");
    return b;
}
W_API(id3dblob, QueryInterface) {
    Blob *b=blob(c);
    if (!w_ptr(c,A(1),16,false) || !w_ptr(c,A(2),8,true)) RET(0x80004003u);
    char iid[40]; w_guid(iid,A(1)); wr64(A(2),0);
    if (strcmp(iid,"00000000-0000-0000-c000-000000000046") &&
        strcmp(iid,"8ba5fb08-5195-40e2-ac58-0d989c3a0102")) RET(0x80004002u);
    ++b->refs; wr64(A(2),(uintptr_t)b); RET(0);
}
W_API(id3dblob, AddRef) { RET(++blob(c)->refs); }
W_API(id3dblob, Release) {
    Blob *b=blob(c);
    unsigned n=--b->refs;
    if (!n && !w_free(W,w_heap(W),b)) w_stop(c,"blob ownership");
    RET(n);
}
W_API(id3dblob, GetBufferPointer) { RET((uintptr_t)blob(c)->bytes); }
W_API(id3dblob, GetBufferSize) { RET(blob(c)->size); }

W_API(d3dcompiler_43, D3DCompile) {
    uint64_t length=A(1),out=A(9),error=A(10);
    if (!w_ptr(c,out,8,true) || (error && !w_ptr(c,error,8,true))) RET(0x80070057u);
    wr64(out,0);
    if (error) wr64(error,0);
    char entry[128]={0}, target[32]={0}, name[512]={0};
    if (!length || length>(4u<<20) || !w_ptr(c,A(0),length,false) ||
        !w_string(c,A(5),false,entry,sizeof entry) || !w_string(c,A(6),false,target,sizeof target) ||
        (A(2) && !w_string(c,A(2),false,name,sizeof name))) RET(0x80070057u);
    w_trace(M,"D3DCOMPILE name=%s entry=%s target=%s length=%lu flags=%#x,%#x rip=%#lx",
            name,entry,target,length,D(7),D(8),SITE);
    if (A(3) || A(4)) w_stop(c,"offline DXBC requires resolved macros and includes");
    size_t size=length+8+strlen(entry)+strlen(target)+strlen(name)+3;
    uint8_t *request=malloc(size);
    if (!request) RET(0x8007000eu);
    wr32((uintptr_t)request,D(7)); wr32((uintptr_t)request+4,D(8));
    char *p=(char *)request+8;
    strcpy(p,entry); p+=strlen(entry)+1;
    strcpy(p,target); p+=strlen(target)+1;
    strcpy(p,name); p+=strlen(name)+1;
    memcpy(p,PTR(0),length);
    for (const Shader *s=shader_cache;s->request;s++) {
        if (s->request_size!=size || memcmp(s->request,request,size)) continue;
        free(request);
        Blob *b=w_alloc(W,w_heap(W),8,sizeof *b+s->dxbc_size);
        if (!b) RET(0x8007000eu);
        gfn methods[]={w_id3dblob_QueryInterface,w_id3dblob_AddRef,w_id3dblob_Release,
                       w_id3dblob_GetBufferPointer,w_id3dblob_GetBufferSize};
        for (unsigned i=0;i<LEN(methods);i++) {
            for (unsigned j=0;j<M->loader->host_count;j++)
                if (M->loader->host[j].fn==methods[i]) b->methods[i]=R_HOST_BASE+16ull*j;
            if (!b->methods[i]) w_stop(c,"missing ID3DBlob binding");
        }
        b->table=(uintptr_t)b->methods; b->size=s->dxbc_size; b->refs=1;
        memcpy(b->bytes,s->dxbc,s->dxbc_size); wr64(out,(uintptr_t)b);
        w_trace(M,"D3DCOMPILE offline_match=1 dxbc_bytes=%zu",s->dxbc_size);
        RET(0);
    }
    char path[96];
    snprintf(path,sizeof path,"dxbc-request-%d-%d.bin",getpid(),gettid());
    int fd=openat(W->saves,path,O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW|O_WRONLY,0600);
    ssize_t n=fd<0?-1:write(fd,request,size);
    if (fd>=0) close(fd);
    free(request);
    w_trace(M,"D3DCOMPILE offline_match=0 private=%s written=%zd expected=%zu",path,n,size);
    w_stop(c,"offline shader required");
}
