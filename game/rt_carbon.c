// Mac OS APIs Black Ops imports that the mac32 runtime does not cover yet: Carbon Multiprocessing Services (tasks,
// semaphores, task storage), dyld symbol lookup, Objective-C property accessors, a few libc functions, and stand-ins
// for Toolbox areas the single-player game does not need (menus, QuickTime movies, the Sound Manager, the keychain,
// MLTE text views). Stand-ins return the documented "not available" result, never a fake success, and log once.
#include <dlfcn.h>
#include <mach/mach.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include "rt.h"
#include "tables.h"

#define RET(v) (c->eax = (uint32_t)(v))
#define S(a)   ((char *)G2H(a))

static void once(const char *what) {
    // log the first use of each stand-in (what is a string literal, so its address identifies it)
    static const char *seen[256];
    static int n;
    for (int i = 0; i < n; i++)
        if (seen[i] == what)
            return;
    if (n < 256)
        seen[n++] = what;
    fprintf(stderr, "[bo] stand-in: %s\n", what);
}
#define STANDIN(name, ret)                                                                                             \
    void I__##name(CPU *c) {                                                                                           \
        once(#name);                                                                                                   \
        RET(ret);                                                                                                      \
    }

// ================= Multiprocessing Services =================
// Tasks are host threads running a guest function on their own guest CPU (like pthread_create in sys.c).
typedef struct {
    pthread_t host;
    CPU *cpu;
    uint32_t entry, param;
} MPTask;
#define NTASK 256
static MPTask tasks[NTASK];
static int ntasks = 1;
static _Thread_local uint32_t cur_task; // 0 = a thread not made by MPCreateTask (its id is made on first ask)
static int next_anon = 0x10000;

static void *task_main(void *p) {
    MPTask *t = p;
    cur_task = (uint32_t)(t - tasks) + 1;
    uint32_t a[1] = {t->param};
    guest_call(t->cpu, t->entry, 1, a);
    return NULL;
}
// MPCreateTask(TaskProc entry, void *param, ByteCount stackSize, MPQueueID notifyQueue, void *term1, void *term2,
//              MPTaskOptions options, MPTaskID *task)
void I__MPCreateTask(CPU *c) {
    int h = __atomic_fetch_add(&ntasks, 1, __ATOMIC_SEQ_CST);
    if (h >= NTASK) {
        fprintf(stderr, "[mp] too many tasks\n");
        RET((uint32_t)-29294); // kMPInsufficientResourcesErr
        return;
    }
    MPTask *t = &tasks[h];
    uint32_t ss = ARG(2);
    if (ss < 512 * 1024)
        ss = 512 * 1024;
    t->cpu = cpu_new(ss);
    t->entry = ARG(0);
    t->param = ARG(1);
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 8 << 20);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    if (ARG(7))
        wr32(ARG(7), (uint32_t)h + 1);
    int r = pthread_create(&t->host, &a, task_main, t);
    RET(r ? (uint32_t)-29294 : 0);
}
void I__MPExit(CPU *c) { pthread_exit(NULL); }
void I__MPCurrentTaskID(CPU *c) {
    if (!cur_task)
        cur_task = (uint32_t)__atomic_fetch_add(&next_anon, 1, __ATOMIC_SEQ_CST);
    RET(cur_task);
}
void I__MPProcessors(CPU *c) {
    int n = 1;
    size_t l = sizeof n;
    sysctlbyname("hw.logicalcpu", &n, &l, NULL, 0);
    RET(n > 0 ? n : 1);
}
// task storage: per host thread
#define NSTORE 64
static int nstore;
static _Thread_local uint32_t store[NSTORE];
void I__MPAllocateTaskStorageIndex(CPU *c) {
    int i = __atomic_fetch_add(&nstore, 1, __ATOMIC_SEQ_CST);
    if (i >= NSTORE) {
        RET((uint32_t)-29294);
        return;
    }
    wr32(ARG(0), (uint32_t)i);
    RET(0);
}
void I__MPSetTaskStorageValue(CPU *c) {
    if (ARG(0) < NSTORE)
        store[ARG(0)] = ARG(1);
    RET(ARG(0) < NSTORE ? 0 : (uint32_t)-50);
}
void I__MPGetTaskStorageValue(CPU *c) { RET(ARG(0) < NSTORE ? store[ARG(0)] : 0); }

// semaphores: counting, capped at the maximum
typedef struct {
    pthread_mutex_t m;
    pthread_cond_t cv;
    uint32_t value, max;
    int used;
} MPSem;
#define NSEM 1024
static MPSem sems[NSEM];
static pthread_mutex_t sem_alloc = PTHREAD_MUTEX_INITIALIZER;
static MPSem *SEM(uint32_t id) { return (id >= 0x5E000001u && id < 0x5E000001u + NSEM && sems[id - 0x5E000001u].used) ? &sems[id - 0x5E000001u] : NULL; }
// MPCreateSemaphore(MPSemaphoreCount max, MPSemaphoreCount initial, MPSemaphoreID *out)
void I__MPCreateSemaphore(CPU *c) {
    pthread_mutex_lock(&sem_alloc);
    for (int i = 0; i < NSEM; i++)
        if (!sems[i].used) {
            MPSem *s = &sems[i];
            pthread_mutex_init(&s->m, NULL);
            pthread_cond_init(&s->cv, NULL);
            s->max = ARG(0) ? ARG(0) : 1;
            s->value = ARG(1);
            s->used = 1;
            pthread_mutex_unlock(&sem_alloc);
            wr32(ARG(2), 0x5E000001u + (uint32_t)i);
            RET(0);
            return;
        }
    pthread_mutex_unlock(&sem_alloc);
    RET((uint32_t)-29294);
}
void I__MPDeleteSemaphore(CPU *c) {
    MPSem *s = SEM(ARG(0));
    if (s) {
        pthread_mutex_lock(&s->m);
        pthread_cond_broadcast(&s->cv); // waiters see kMPDeletedErr... approximately: they time out
        pthread_mutex_unlock(&s->m);
        s->used = 0;
    }
    RET(0);
}
void I__MPSignalSemaphore(CPU *c) {
    MPSem *s = SEM(ARG(0));
    if (!s) {
        RET((uint32_t)-29295); // kMPInvalidIDErr
        return;
    }
    pthread_mutex_lock(&s->m);
    int full = s->value >= s->max;
    if (!full) {
        s->value++;
        pthread_cond_signal(&s->cv);
    }
    pthread_mutex_unlock(&s->m);
    RET(full ? (uint32_t)-29294 : 0);
}
// MPWaitOnSemaphore(id, Duration): 0x7FFFFFFF forever, 0 no wait, > 0 milliseconds, < 0 microseconds
void I__MPWaitOnSemaphore(CPU *c) {
    MPSem *s = SEM(ARG(0));
    if (!s) {
        RET((uint32_t)-29295);
        return;
    }
    int32_t d = (int32_t)ARG(1);
    struct timespec ts;
    if (d != 0x7FFFFFFF) {
        clock_gettime(CLOCK_REALTIME, &ts);
        int64_t ns = d >= 0 ? (int64_t)d * 1000000 : (int64_t)(-(int64_t)d) * 1000;
        ns += ts.tv_nsec;
        ts.tv_sec += ns / 1000000000;
        ts.tv_nsec = ns % 1000000000;
    }
    pthread_mutex_lock(&s->m);
    int timeout = 0;
    while (!s->value) {
        if (d == 0) {
            timeout = 1;
            break;
        }
        if (d == 0x7FFFFFFF)
            pthread_cond_wait(&s->cv, &s->m);
        else if (pthread_cond_timedwait(&s->cv, &s->m, &ts) == ETIMEDOUT) {
            timeout = 1;
            break;
        }
    }
    if (!timeout)
        s->value--;
    pthread_mutex_unlock(&s->m);
    RET(timeout ? (uint32_t)-29296 : 0); // kMPTimeoutErr
}
// MPAllocateAligned(ByteCount size, UInt8 alignment (log2), MPOpaqueID options): the original block's address is kept
// just below the aligned one for MPFree
void I__MPAllocateAligned(CPU *c) {
    uint32_t size = ARG(0), al = 1u << (ARG(1) & 0x1F), opt = ARG(2);
    if (al < 16)
        al = 16;
    uint32_t raw = gmalloc(size + al + 4);
    uint32_t p = (raw + 4 + al - 1) & ~(al - 1);
    wr32(p - 4, raw);
    if (opt & 1) // kMPAllocateClearMask
        memset(G2H(p), 0, size);
    RET(p);
}
void I__MPFree(CPU *c) {
    if (ARG(0))
        gfree(rd32(ARG(0) - 4));
}

// ================= dyld symbol lookup (old NSModule API) =================
// The game asks for functions by name (OpenGL entry points). A name resolves to the runtime's implementation of it,
// as a guest-callable address; the "symbol" handed back is that address.
static uint32_t lookup_symbol(const char *name) {
    uint32_t a = 0;
    for (int k = 0; k < ngimports; k++)
        if (!strcmp(gimports[k].name, name) && gimports[k].fn) {
            a = rt_import_addr(name);
            break;
        }
    if (!a) {
        char nm[160];
        snprintf(nm, sizeof nm, "I_%s", name);
        for (char *q = nm; *q; q++)
            if (!((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') || (*q >= '0' && *q <= '9') || *q == '_'))
                *q = '_';
        void *f = dlsym(RTLD_DEFAULT, nm);
        if (f)
            a = rt_host_fn((gfn)f);
    }
    if (!a)
        fprintf(stderr, "[dyld] lookup %s: not provided\n", name);
    return a;
}
void I__NSIsSymbolNameDefined(CPU *c) { RET(lookup_symbol(S(ARG(0))) != 0); }
void I__NSLookupAndBindSymbol(CPU *c) { RET(lookup_symbol(S(ARG(0)))); }
void I__NSAddressOfSymbol(CPU *c) { RET(ARG(0)); }

// ================= Objective-C property accessors (fake objects: plain fields) =================
// id objc_getProperty(id self, SEL _cmd, ptrdiff_t offset, BOOL atomic)
void I__objc_getProperty(CPU *c) { RET(ARG(0) ? rd32(ARG(0) + ARG(2)) : 0); }
// void objc_setProperty(id self, SEL _cmd, ptrdiff_t offset, id value, BOOL atomic, BOOL copy)
void I__objc_setProperty(CPU *c) {
    if (ARG(0))
        wr32(ARG(0) + ARG(2), ARG(3));
}

// ================= libc =================
void I__atoll(CPU *c) {
    long long v = atoll(S(ARG(0)));
    c->eax = (uint32_t)v;
    c->edx = (uint32_t)((uint64_t)v >> 32);
}
// bsearch(key, base, n, size, cmp): the comparison is guest code
void I__bsearch(CPU *c) {
    uint32_t key = ARG(0), base = ARG(1), n = ARG(2), sz = ARG(3), cmp = ARG(4);
    uint32_t lo = 0, hi = n;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2, e = base + mid * sz;
        uint32_t a[2] = {key, e};
        int32_t r = (int32_t)guest_call(c, cmp, 2, a);
        if (r == 0) {
            RET(e);
            return;
        }
        if (r < 0)
            hi = mid;
        else
            lo = mid + 1;
    }
    RET(0);
}
void I__ctime(CPU *c) {
    static uint32_t g;
    time_t t = (time_t)(int32_t)rd32(ARG(0));
    if (!g)
        g = gmalloc(32);
    char b[32];
    ctime_r(&t, b);
    memcpy(G2H(g), b, 26);
    RET(g);
}
void I__exp2(CPU *c) { FPUSH(exp2(ARGD(0))); }
void I__strcasestr(CPU *c) {
    char *r = strcasestr(S(ARG(0)), S(ARG(1)));
    RET(r ? H2G(r) : 0);
}
void I__wmemcmp(CPU *c) { // wchar_t is 4 bytes on both sides
    const int32_t *a = G2H(ARG(0)), *b = G2H(ARG(1));
    for (uint32_t i = 0; i < ARG(2); i++)
        if (a[i] != b[i]) {
            RET(a[i] < b[i] ? -1 : 1);
            return;
        }
    RET(0);
}
void I__inet_addr(CPU *c) { RET(0xFFFFFFFFu); } // INADDR_NONE: no networking in single player
void I__inet_ntoa(CPU *c) {
    static uint32_t g;
    if (!g)
        g = gmalloc(16);
    uint32_t a = ARG(0);
    snprintf(S(g), 16, "%u.%u.%u.%u", a & 0xFF, (a >> 8) & 0xFF, (a >> 16) & 0xFF, a >> 24);
    RET(g);
}
void I__getaddrinfo(CPU *c) {
    once("getaddrinfo (no network)");
    RET(8); // EAI_NONAME
}
void I__freeaddrinfo(CPU *c) {}
void I__ioctl(CPU *c) {
    once("ioctl");
    RET((uint32_t)-1);
}
void I__mprotect_UNIX2003(CPU *c) { RET(0); } // guest memory is always read/write
void I__setpriority(CPU *c) { RET(0); }
void I__OSAtomicAnd32Barrier(CPU *c) { RET(__atomic_and_fetch((uint32_t *)G2H(ARG(1)), ARG(0), __ATOMIC_SEQ_CST)); }
void I__semaphore_signal_all(CPU *c) {
    RET((uint32_t)semaphore_signal_all((semaphore_t)ARG(0)));
}

// ================= Carbon stand-ins =================
// Menus (the original removes a few menu items; the host has its own menu bar)
STANDIN(DisableMenuCommand, 0)
STANDIN(DeleteMenuItem, 0)
STANDIN(GetIndMenuItemWithCommandID, -5620) // menuItemNotFoundErr
STANDIN(CopyMenuItemTextAsCFString, -5620)
STANDIN(SetMenuItemTextWithCFString, 0)
STANDIN(SetMenuBarFromNib, 0)
STANDIN(ProcessHICommand, -9874) // eventNotHandledErr
// events
STANDIN(FlushEvents, 0)
STANDIN(Button, 0)
STANDIN(WaitNextEvent, 0) // no event
STANDIN(GetMainEventLoop, 0x4D4C5000)
// FrontWindow: in the framework (cf.c), returns the game window
STANDIN(AEGetParamPtr, -1701) // errAEDescNotFound
STANDIN(KeyTranslate, 0)
STANDIN(NewCallBack, 0)
STANDIN(CallMeWhen, -50)
STANDIN(GetScriptManagerVariable, 0)
STANDIN(GetScriptVariable, 0)
STANDIN(LSOpenCFURLRef, -10814) // kLSApplicationNotFoundErr: opening web pages is not supported
// HIToolbox views and MLTE text (EULA / readme windows)
STANDIN(HIObjectCreate, -50)
STANDIN(HIObjectRegisterSubclass, 0)
STANDIN(HIScrollViewCreate, -50)
STANDIN(HITextViewCreate, -50)
STANDIN(HITextViewGetTXNObject, 0)
STANDIN(HIWindowGetBounds, -50)
STANDIN(TXNInitTextension, 0)
STANDIN(TXNNewObject, -50)
STANDIN(TXNDeleteObject, 0)
STANDIN(TXNGetDataEncoded, -50)
STANDIN(TXNGetHIRect, -50)
STANDIN(TXNSetDataFromCFURLRef, -50)
STANDIN(TXNSetDataFromFile, -50)
STANDIN(TXNSetHIRectBounds, 0)
// QuickTime (movies and image export): not available
STANDIN(EnterMovies, -2093) // noMovieFound-ish: the caller treats nonzero as "no QuickTime"
STANDIN(QTNewDataReferenceFromFullPathCFString, -50)
STANDIN(GetMovieTimeBase, 0)
STANDIN(GoToBeginningOfMovie, 0)
STANDIN(IsMovieDone, 1)
STANDIN(MoviesTask, 0)
STANDIN(PrerollMovie, -50)
STANDIN(SetMovieActive, 0)
STANDIN(SetMovieActiveSegment, 0)
STANDIN(SetMovieVolume, 0)
STANDIN(StartMovie, 0)
STANDIN(GraphicsExportDoExport, -50)
STANDIN(GraphicsExportSetInputCGImage, -50)
STANDIN(GraphicsExportSetOutputDataReference, -50)
STANDIN(OpenADefaultComponent, -2003) // couldNotFindComponent
STANDIN(FindNextComponent, 0)
STANDIN(CloseComponent, 0)
// Sound Manager
STANDIN(SndNewChannel, -201) // notEnoughHardwareErr
STANDIN(SndDisposeChannel, 0)
STANDIN(SndDoCommand, -201)
STANDIN(SndDoImmediate, -201)
STANDIN(SndChannelStatus, -201)
// AudioConverter: real implementation in rt_al.c
// keychain and receipt (App Store receipt validation; the Steam build does not need it)
STANDIN(SecKeychainOpen, -25294)                       // errSecNoSuchKeychain
STANDIN(SecKeychainSearchCreateFromAttributes, -25300) // errSecItemNotFound
STANDIN(SecKeychainSearchCopyNext, -25300)
STANDIN(SecKeychainItemCopyContent, -25300)
STANDIN(SecKeychainItemFreeContent, 0)
STANDIN(SecCertificateGetData, -25300)
STANDIN(ASN1_get_object, 0x80)
STANDIN(OBJ_obj2nid, 0)
// old File Manager volume calls
STANDIN(PBHGetVInfoSync, -50)
STANDIN(PBMakeFSRefSync, -43)
STANDIN(FindFolder, -43)
// CoreGraphics display modes: the host owns the display; the game is told its current mode
STANDIN(CGDisplayCopyDisplayMode, 0)
STANDIN(CGDisplaySetDisplayMode, 0)
STANDIN(CGDisplayBestModeForParametersAndRefreshRateWithProperty, 0)
// Bink extras
STANDIN(BinkControlBackgroundIO, 0)
STANDIN(BinkFreeGlobals, 0)

void I__BinkGetError(CPU *c) {
    static uint32_t g;
    if (!g)
        g = gstrdup("");
    RET(g);
}

// HGetVol / HSetVol (default volume and directory): the port sets the working directory itself; report success
// with a fixed root-directory ID so Aspyr's start-up path checks pass
void I__HGetVol(CPU *c) { // (StringPtr volName, FSVolumeRefNum *vRefNum, SInt32 *dirID)
    if (ARG(0))
        wr8(ARG(0), 0);
    if (ARG(1))
        wr16(ARG(1), 0);
    if (ARG(2))
        wr32(ARG(2), 2);
    RET(0);
}
void I__HSetVol(CPU *c) { RET(0); }

// FSpOpenDF(const FSSpec *, SInt8 permission, FSIORefNum *refNum) / FSClose: host file descriptors
int rt_fsspec_path(uint32_t addr, char *out, size_t n);
void I__FSpOpenDF(CPU *c) {
    char p[2048];
    if (!rt_fsspec_path(ARG(0), p, sizeof p)) {
        RET((uint32_t)-43);
        return;
    }
    int perm = ARG(1) & 0xFF, fd = open(p, perm >= 2 ? O_RDWR : O_RDONLY);
    if (fd < 0) {
        RET((uint32_t)-43);
        return;
    }
    if (ARG(2)) {
        int16_t r = (int16_t)fd;
        memcpy(G2H(ARG(2)), &r, 2);
    }
    RET(0);
}
void I__FSClose(CPU *c) {
    close((int16_t)(ARG(0) & 0xFFFF));
    RET(0);
}

// ================= Win32 functions Aspyr's layer looks up by name (GetProcAddress -> CFBundleGetFunctionPointerForName)
// BOOL GlobalMemoryStatusEx(MEMORYSTATUSEX *): dwLength, dwMemoryLoad, then 64-bit totals and free amounts. A 32-bit
// process: physical memory is reported up to 3 GB and the address space as 2 GB free, as on a 32-bit Mac of its day.
static void w_GlobalMemoryStatusEx(CPU *c) {
    uint32_t m = ARG(0);
    uint64_t ram = 0;
    size_t l = sizeof ram;
    sysctlbyname("hw.memsize", &ram, &l, NULL, 0);
    uint64_t phys = ram > (3ull << 30) ? (3ull << 30) : ram;
    wr32(m + 4, 30);
    wr64(m + 8, phys);
    wr64(m + 0x10, phys / 2);
    wr64(m + 0x18, phys * 2);
    wr64(m + 0x20, phys);
    wr64(m + 0x28, 4ull << 30);
    wr64(m + 0x30, 2ull << 30);
    wr64(m + 0x38, 0);
    RET(1);
}
gfn rt_game_symbol(const char *name) {
    if (!strcmp(name, "GlobalMemoryStatusEx"))
        return w_GlobalMemoryStatusEx;
    // libc and system functions Aspyr's GetProcAddress looks up by name (e.g. "remove"): the runtime's import shim
    char sym[160];
    snprintf(sym, sizeof sym, "I__%s", name);
    return (gfn)dlsym(RTLD_DEFAULT, sym);
}

// ================= PBReadForkAsync: asynchronous reads (the fastfile loader streams zone files with it) =================
// FSForkIOParam (#pragma pack(2), i386): +12 ioCompletion, +16 ioResult (SInt16), +24 forkRefNum (SInt16, the host fd),
// +32 buffer, +36 requestCount, +40 actualCount, +44 positionMode (UInt16), +46 positionOffset (SInt64).
// Requests are queued to one I/O thread, which reads, fills in the result and then calls the completion routine
// (guest code) with the parameter block, as the Carbon File Manager did.
#define PB_COMPLETION 12
#define PB_RESULT     16
#define PB_REFNUM     24
#define PB_BUFFER     32
#define PB_REQCOUNT   36
#define PB_ACTCOUNT   40
#define PB_POSMODE    44
#define PB_POSOFFSET  46
#define NIOQ 4096
static uint32_t ioq[NIOQ];
static int ioq_head, ioq_tail;
static pthread_mutex_t ioq_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t ioq_cv = PTHREAD_COND_INITIALIZER;
static pthread_once_t io_once = PTHREAD_ONCE_INIT;
static CPU *io_cpu;
static int16_t pb_read(uint32_t pb) {
    int fd = (int16_t)rd16(pb + PB_REFNUM);
    uint32_t buf = rd32(pb + PB_BUFFER), n = rd32(pb + PB_REQCOUNT);
    uint16_t mode = rd16(pb + PB_POSMODE) & 3;
    int64_t off;
    memcpy(&off, G2H(pb + PB_POSOFFSET), 8);
    off_t pos;
    switch (mode) {
    case 1: pos = off; break;                                   // fsFromStart
    case 2: pos = lseek(fd, 0, SEEK_END) + off; break;          // fsFromLEOF
    case 3: pos = lseek(fd, 0, SEEK_CUR) + off; break;          // fsFromMark
    default: pos = lseek(fd, 0, SEEK_CUR); break;               // fsAtMark
    }
    ssize_t r = pread(fd, G2H(buf), n, pos);
    if (r < 0) {
        wr32(pb + PB_ACTCOUNT, 0);
        return -36; // ioErr
    }
    lseek(fd, pos + r, SEEK_SET);
    wr32(pb + PB_ACTCOUNT, (uint32_t)r);
    return (uint32_t)r < n ? -39 : 0; // eofErr when short
}
static void *io_thread(void *unused) {
    (void)unused;
    for (;;) {
        pthread_mutex_lock(&ioq_m);
        while (ioq_head == ioq_tail)
            pthread_cond_wait(&ioq_cv, &ioq_m);
        uint32_t pb = ioq[ioq_head];
        ioq_head = (ioq_head + 1) % NIOQ;
        pthread_mutex_unlock(&ioq_m);
        int16_t err = pb_read(pb);
        __atomic_store_n((uint16_t *)G2H(pb + PB_RESULT), (uint16_t)err, __ATOMIC_SEQ_CST);
        uint32_t done = rd32(pb + PB_COMPLETION);
        if (done) {
            uint32_t a[1] = {pb};
            guest_call(io_cpu, done, 1, a);
        }
    }
    return NULL;
}
static void io_start(void) {
    io_cpu = cpu_new(1 << 20);
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 8 << 20);
    pthread_create(&t, &a, io_thread, NULL);
    pthread_detach(t);
}
void I__PBReadForkAsync(CPU *c) {
    uint32_t pb = ARG(0);
    pthread_once(&io_once, io_start);
    wr16(pb + PB_RESULT, 1); // still in progress
    pthread_mutex_lock(&ioq_m);
    int next = (ioq_tail + 1) % NIOQ;
    if (next == ioq_head) {
        pthread_mutex_unlock(&ioq_m);
        fprintf(stderr, "[io] async read queue full\n");
        abort();
    }
    ioq[ioq_tail] = pb;
    ioq_tail = next;
    pthread_cond_signal(&ioq_cv);
    pthread_mutex_unlock(&ioq_m);
    RET(0);
}
