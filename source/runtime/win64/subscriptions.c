// Local, process-scoped part of the common64 callback contract. The Win64
// object layout stores the event id at +12. Registration does not initialize
// any platform, generate events, authenticate a user or grant an entitlement.
#include "win.h"
struct Subscription {
    Subscription *next;
    uint64_t object, key;
    bool call_result;
};

static void subscribe(CPU *c, bool result) {
    uint64_t object=A(0), key=result?A(1):D(1);
    if (!w_ptr(c,object,16,!result)) r_fault(c,SITE,"invalid platform callback object");
    Subscription *item=malloc(sizeof *item);
    if (!item) r_fault(c,SITE,"platform subscription allocation");
    LOCK(W);
    if (result) {
        for (Subscription *s=W->subscriptions;s;s=s->next) {
            if (s->call_result && s->key==key) {
                s->object=object;
                UNLOCK(W);
                free(item);
                w_trace(M,"PLATFORM replace result=%lu object=%#lx",key,object);
                return;
            }
        }
    } else wr32(object+12,(uint32_t)key);
    *item=(Subscription){W->subscriptions,object,key,result};
    W->subscriptions=item;
    UNLOCK(W);
    w_trace(M,"PLATFORM register kind=%s key=%lu object=%#lx vtable=%#lx",
            result?"result":"callback",key,object,rd64(object));
}

static void unsubscribe(CPU *c, bool result) {
    unsigned removed=0;
    LOCK(W);
    Subscription **slot=&W->subscriptions;
    while (*slot) {
        Subscription *s=*slot;
        if (s->call_result==result && (result?s->key==A(1):s->object==A(0))) {
            *slot=s->next;
            free(s); removed++;
        } else slot=&s->next;
    }
    UNLOCK(W);
    w_trace(M,"PLATFORM unregister kind=%s object=%#lx removed=%u",
            result?"result":"callback",A(0),removed);
}

void w_subscriptions_close(WinProcess *p) {
    while (p->subscriptions) {
        Subscription *s=p->subscriptions;
        p->subscriptions=s->next;
        free(s);
    }
}
W_API(common64, SteamAPI_RegisterCallback) { subscribe(c,false); }
W_API(common64, SteamAPI_UnregisterCallback) { unsubscribe(c,false); }
W_API(common64, SteamAPI_RegisterCallResult) { subscribe(c,true); }
W_API(common64, SteamAPI_UnregisterCallResult) { unsubscribe(c,true); }

// No Galaxy service is linked into the Android process. The unmodified EXE
// checks both the initialization flag and Friends before taking its offline
// path (0x14034cc29..0x14034cd1c). Never manufacture a user or an interface.
static void unavailable(CPU *c) {
    w_trace(M,"PLATFORM %s Galaxy=unavailable result=0 rip=%#lx",
            M->loader->host[M->active_token].symbol,SITE);
    RET(0);
}
W_API(common64, SteamAPI_Init) { unavailable(c); }
W_API(common64, SteamFriends) { unavailable(c); }
// Language lookup checks for a missing platform before using the guest locale.
W_API(common64, SteamApps) { unavailable(c); }
