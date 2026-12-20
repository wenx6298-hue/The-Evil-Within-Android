// DEV_DISCOVERY only. An ADB reverse connection to a read-only PC file.
// The app UID has no access to this shell-only diagnostic transport.
#include "win.h"
#include <errno.h>
#include <stddef.h>
#include <sys/socket.h>
#include <sys/un.h>

static bool receive_all(int fd,void *buf,size_t n) {
    while (n) {
        ssize_t rc=recv(fd,buf,n,0);
        if (rc<0 && errno==EINTR) continue;
        if (rc<=0) return false;
        n-=rc; buf=(char *)buf+rc;
    }
    return true;
}
static bool send_all(int fd,const void *buf,size_t n) {
    while (n) {
        ssize_t rc=send(fd,buf,n,MSG_NOSIGNAL);
        if (rc<0 && errno==EINTR) continue;
        if (rc<=0) return false;
        n-=rc; buf=(const char *)buf+rc;
    }
    return true;
}
void w_open_pages(CPU *c) {
    const char *ticket=getenv("TEW1_G3_PAGES");
    if (getuid()!=2000 || !ticket || strlen(ticket)!=64 ||
        strspn(ticket,"0123456789abcdef")!=64) FAIL(2,INVALID);
    struct sockaddr_un addr={.sun_family=AF_UNIX};
    int n=snprintf(addr.sun_path+1,sizeof(addr.sun_path)-1,"tew1_g3_%.24s",ticket);
    int sock=socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0);
    struct timeval timeout={.tv_sec=4};
    unsigned char info[36];
    if (sock<0 || setsockopt(sock,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof timeout) ||
        setsockopt(sock,SOL_SOCKET,SO_SNDTIMEO,&timeout,sizeof timeout) ||
        connect(sock,(struct sockaddr *)&addr,offsetof(struct sockaddr_un,sun_path)+1+n) ||
        !send_all(sock,ticket+24,40) || !receive_all(sock,info,sizeof info) ||
        memcmp(info,"VT01",4) || rd64((uintptr_t)info+4)!=3547940032ull) {
        w_trace(M,"PC_PAGES connect failed errno=%d",errno);
        if (sock>=0) close(sock);
        FAIL(53,INVALID);
    }
    Obj *o=w_obj(FILE_OBJ);
    if (!o) { close(sock); FAIL(8,INVALID); }
    o->fd=sock;
    o->readable=true;
    o->pc_pages=true;
    o->overlapped=(D(5)&0x40000000)!=0;
    o->unbuffered=(D(5)&0x20000000)!=0;
    o->param=D(2);
    memcpy(&o->size,info+4,8);
    memcpy(o->file_times,info+12,24);
    LOCK(W);
    for (unsigned i=0;i<MAX_HANDLES;i++) {
        Obj *old=W->handles[i].obj;
        if (old && old->pc_pages && (!(old->param&1) || !(D(2)&1))) {
            UNLOCK(W); close(sock); free(o); FAIL(32,INVALID);
        }
    }
    uint64_t handle=w_new_locked(W,o);
    UNLOCK(W);
    if (!handle) { close(sock); free(o); FAIL(8,INVALID); }
    w_trace(M,"PC_PAGES handle=%#lx size=%lu transport=USB read_only=1",handle,o->size);
    w_error(c,0); RET(handle);
}

off_t w_pages_seek(Obj *o,int64_t delta,unsigned origin) {
    int64_t pos=origin==0?0:origin==1?o->start:o->size;
    if (__builtin_add_overflow(pos,delta,&pos) || pos<0) return -1;
    o->start=pos;
    return pos;
}
ssize_t w_pages_read(CPU *c,Obj *o,void *buf,uint32_t n) {
    if (o->start>=o->size || !n) return 0;
    if (n>o->size-o->start) n=o->size-o->start;
    uint8_t query[12];
    uint32_t response=0;
    memcpy(query,&o->start,8);
    memcpy(query+8,&n,4);
    bool ok=send_all(o->fd,query,sizeof query) && receive_all(o->fd,&response,4) && response==n &&
            receive_all(o->fd,buf,n);
    w_trace(M,"PC_PAGES offset=%lu requested=%u actual=%u",o->start,n,ok?n:0);
    if (!ok) { errno=EIO; return -1; }
    o->start+=n;
    return n;
}
