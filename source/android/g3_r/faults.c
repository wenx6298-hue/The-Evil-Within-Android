// Report native faults separately from deliberate VM stops. Keep ART's
// original signal actions and leave fatal delivery to the platform.
#include "win.h"
#include <dlfcn.h>
#include <signal.h>
#include <ucontext.h>

static _Thread_local RMachine *current;
static const int signals[]={SIGSEGV,SIGBUS,SIGILL,SIGFPE,SIGABRT};
static struct sigaction previous[LEN(signals)];
static uintptr_t image;

static void chars(char **p,const char *s) { while (*s) *(*p)++=*s++; }
static void field(char **p,const char *name,uint64_t value) {
    chars(p,name); chars(p,"=0x");
    for (int i=60;i>=0;i-=4) *(*p)++="0123456789abcdef"[(value>>i)&15];
    *(*p)++=' ';
}
static void fatal(int sig,siginfo_t *info,void *data) {
    RMachine *m=current;
    if (m && m->win && m->win->process && m->win->process->trace_fd>=0) {
        ucontext_t *u=data;
        char line[1024],*p=line;
        chars(&p,"TEW1_G3_R FAULT ");
        field(&p,"sig",sig); field(&p,"code",info->si_code);
        field(&p,"address",(uintptr_t)info->si_addr);
        field(&p,"pc",u->uc_mcontext.pc); field(&p,"elf_base",image);
        field(&p,"lr",u->uc_mcontext.regs[30]); field(&p,"sp",u->uc_mcontext.sp);
        field(&p,"fn",m->cpu.fn); field(&p,"last_site",m->win->last_site);
        field(&p,"rsp",m->cpu.rsp); field(&p,"rax",m->cpu.rax); field(&p,"rcx",m->cpu.rcx);
        field(&p,"rdx",m->cpu.rdx); field(&p,"r8",m->cpu.r8); field(&p,"r9",m->cpu.r9);
        field(&p,"tid",m->win->tid);
        *p++='\n';
        ssize_t written=write(m->win->process->trace_fd,line,p-line);
        (void)written;
    }
    for (unsigned i=0;i<LEN(signals);i++) if (sig==signals[i]) {
        const struct sigaction *old=&previous[i];
        if (old->sa_handler==SIG_DFL || old->sa_handler==SIG_IGN) {
            sigaction(sig,old,NULL);
            raise(sig);
        } else if (old->sa_flags&SA_SIGINFO) old->sa_sigaction(sig,info,data);
        else old->sa_handler(sig);
        return;
    }
}
void w_attach_faults(RMachine *m) {
    current=m;
    if (m!=m->win->process->main) return;
    Dl_info obj;
    if (dladdr((const void *)fatal,&obj)) image=(uintptr_t)obj.dli_fbase;
    struct sigaction sa={.sa_sigaction=fatal,.sa_flags=SA_SIGINFO|SA_ONSTACK};
    sigemptyset(&sa.sa_mask);
    for (unsigned i=0;i<LEN(signals);i++) sigaction(signals[i],&sa,&previous[i]);
}
void w_detach_faults(void) {
    if (current && current==current->win->process->main)
        for (unsigned i=0;i<LEN(signals);i++) sigaction(signals[i],&previous[i],NULL);
    current=NULL;
}
