/* Threads, events, semaphores and mutexes. One global lock and condition
 * variable serve every object, which is simple and enough for a few threads. */
#define _GNU_SOURCE
#include "loader.h"
#include <errno.h>
#include <pthread.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <stdlib.h>
#include <signal.h>
#include <sys/wait.h>
#include <time.h>

#define FN(name) uint64_t name(uint32_t *a)
enum { S_EVENT, S_SEM, S_MUTEX, S_THREAD, S_PROCESS };
struct sobj {
    int kind, manual, signaled;             /* event; a finished thread is signaled */
    int count, max;                         /* semaphore */
    uint32_t owner; int recursion;          /* mutex */
    int suspended; uint32_t start, param, stack, exit_code;   /* thread */
    int pid;                                /* child process: signaled once it has ended */
    int native;                             /* the child is a Linux program, not a second copy of this one running an exe */
    int stop_pid;                           /* event: setting it asks this native child to stop (SIGTERM) */
};
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;

static uint32_t make(struct sobj init)
{
    struct sobj *o = malloc(sizeof *o);
    *o = init;
    return new_handle(H_SYNC, -1, o);
}

FN(k_CreateEventA) { set_err(0); return make((struct sobj){ .kind = S_EVENT, .manual = a[1], .signaled = a[2] }); }
FN(k_CreateSemaphoreA) { set_err(0); return make((struct sobj){ .kind = S_SEM, .count = a[1], .max = a[2] }); }
FN(k_CreateMutexA) { set_err(0); return make((struct sobj){ .kind = S_MUTEX, .owner = a[1] ? teb()[9] : 0, .recursion = a[1] ? 1 : 0 }); }

static uint64_t set_event(uint32_t h_, int value)
{
    struct handle *h = get_handle(h_, H_SYNC); struct sobj *o = h ? h->obj : NULL;
    if (!o || o->kind != S_EVENT) { set_err(6); return 0; }
    if (value && o->stop_pid) kill(o->stop_pid, SIGTERM);
    pthread_mutex_lock(&lock);
    o->signaled = value;
    if (value) pthread_cond_broadcast(&cond);
    pthread_mutex_unlock(&lock);
    return 1;
}
FN(k_SetEvent) { return set_event(a[0], 1); }
FN(k_ResetEvent) { return set_event(a[0], 0); }

FN(k_ReleaseSemaphore)
{
    struct handle *h = get_handle(a[0], H_SYNC); struct sobj *o = h ? h->obj : NULL;
    if (!o || o->kind != S_SEM) { set_err(6); return 0; }
    pthread_mutex_lock(&lock);
    int ok = o->count + (int)a[1] <= o->max;
    if (ok) { if (a[2]) *(uint32_t *)P(a[2]) = o->count; o->count += a[1]; pthread_cond_broadcast(&cond); }
    pthread_mutex_unlock(&lock);
    return ok;
}

FN(k_ReleaseMutex)
{
    struct handle *h = get_handle(a[0], H_SYNC); struct sobj *o = h ? h->obj : NULL;
    if (!o || o->kind != S_MUTEX || o->owner != teb()[9]) { set_err(288); return 0; }
    pthread_mutex_lock(&lock);
    if (!--o->recursion) { o->owner = 0; pthread_cond_broadcast(&cond); }
    pthread_mutex_unlock(&lock);
    return 1;
}

static int try_take(struct sobj *o, uint32_t me)
{
    switch (o->kind) {
    case S_EVENT: if (!o->signaled) return 0; if (!o->manual) o->signaled = 0; return 1;
    case S_SEM: if (o->count <= 0) return 0; o->count--; return 1;
    case S_MUTEX: if (o->owner && o->owner != me) return 0; o->owner = me; o->recursion++; return 1;
    default: return o->signaled;
    }
}

FN(k_WaitForSingleObject)
{
    struct handle *h = get_handle(a[0], H_SYNC);
    if (!h) return get_handle(a[0], H_FILE) ? 0 : INVALID;
    struct sobj *o = h->obj; uint32_t me = teb()[9], r = 0;
    struct timespec until; clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += a[1] / 1000; until.tv_nsec += (a[1] % 1000) * 1000000l;
    if (until.tv_nsec >= 1000000000l) { until.tv_sec++; until.tv_nsec -= 1000000000l; }
    pthread_mutex_lock(&lock);
    while (!try_take(o, me)) {
        if (a[1] == INVALID) pthread_cond_wait(&cond, &lock);
        else if (!a[1] || pthread_cond_timedwait(&cond, &lock, &until) == ETIMEDOUT) { r = try_take(o, me) ? 0 : 0x102; break; }
    }
    pthread_mutex_unlock(&lock);
    return r;
}

static __thread struct sobj *this_thread;    /* the thread object of a thread made by CreateThread */
static void thread_body(void *arg)
{
    struct sobj *o = arg; this_thread = o;
    pthread_mutex_lock(&lock);
    while (o->suspended > 0) pthread_cond_wait(&cond, &lock);
    pthread_mutex_unlock(&lock);
    o->exit_code = (uint32_t)guest_call(o->start, 1, o->param);
    pthread_mutex_lock(&lock);
    o->signaled = 1; pthread_cond_broadcast(&cond);
    pthread_mutex_unlock(&lock);
}
static void *thread_main(void *arg)
{
    guest_thread_run(thread_body, arg, ((struct sobj *)arg)->stack);
    return NULL;
}

FN(k_CreateThread)
{
    struct sobj *o = malloc(sizeof *o);
    *o = (struct sobj){ .kind = S_THREAD, .manual = 1, .suspended = (a[4] & 4) ? 1 : 0, .start = a[2], .param = a[3], .stack = a[1] };
    pthread_t t; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&t, &at, thread_main, o)) { free(o); set_err(8); return 0; }
    uint32_t h = new_handle(H_SYNC, -1, o);
    if (a[5]) *(uint32_t *)P(a[5]) = h;      /* the handle doubles as the reported thread id */
    LOG("CreateThread(start %#x, param %#x)%s", a[2], a[3], o->suspended ? " suspended" : "");
    return h;
}

FN(k_ResumeThread)
{
    struct handle *h = get_handle(a[0], H_SYNC); struct sobj *o = h ? h->obj : NULL;
    if (!o || o->kind != S_THREAD) return INVALID;
    pthread_mutex_lock(&lock);
    int prev = o->suspended;
    if (prev > 0) o->suspended--;
    pthread_cond_broadcast(&cond);
    pthread_mutex_unlock(&lock);
    return prev;
}
FN(k_GetExitCodeThread)
{
    struct handle *h = get_handle(a[0], H_SYNC); struct sobj *o = h ? h->obj : NULL;
    if (a[0] == 0xfffffffe) { *(uint32_t *)P(a[1]) = 259; return 1; }          /* the calling thread itself: still running */
    if (!o || o->kind != S_THREAD) { set_err(6); return 0; }
    *(uint32_t *)P(a[1]) = o->signaled ? o->exit_code : 259;                    /* STILL_ACTIVE */
    return 1;
}
FN(k_GetThreadId) { return a[0] == 0xfffffffe ? teb()[9] : get_handle(a[0], H_SYNC) ? a[0] : 0; }   /* a thread's handle doubles as its id */
/* ExitThread: the thread ends here, without returning into the code that called. Only this thread is ended (the
 * exit system call, not exit()), and nothing is unwound: the frames below are the game's. */
FN(k_ExitThread)
{
    struct sobj *o = this_thread;
    if (!o) { LOG("ExitThread(%u) on the main thread: the program ends", a[0]); _exit((int)a[0]); }
    pthread_mutex_lock(&lock);
    o->exit_code = a[0]; o->signaled = 1; pthread_cond_broadcast(&cond);
    pthread_mutex_unlock(&lock);
    syscall(SYS_exit, 0);
    return 0;
}
FN(k_FreeLibraryAndExitThread) { uint32_t code[1] = { a[1] }; return k_ExitThread(code); }
/* NtGetNextThread(process, thread, access, attributes, flags, out): hooking libraries walk the threads with it to
 * pause them while they patch code. "No more entries" at once: nothing gets paused, as with the other ways to list
 * threads here. */
FN(k_NtGetNextThread) { (void)a; return 0x8000001Au; }
FN(k_SuspendThread) { LOG("SuspendThread(%#x) on a running thread is not supported yet", a[0]); return INVALID; }
FN(k_TerminateThread) { LOG("TerminateThread(%#x) is not supported yet", a[0]); return 0; }
FN(k_SetThreadPriority) { return 1; }
FN(k_GetThreadPriority) { return 0; }

/* ---- child processes: a handle that becomes signaled when the child ends ---- */
static void *reap(void *arg)
{
    struct sobj *o = arg; int st = 0;
    while (waitpid(o->pid, &st, 0) < 0 && errno == EINTR) ;
    pthread_mutex_lock(&lock);
    o->exit_code = WIFEXITED(st) ? (uint32_t)WEXITSTATUS(st) : 1;
    o->signaled = 1; pthread_cond_broadcast(&cond);
    pthread_mutex_unlock(&lock);
    return NULL;
}
static int native_pids[16], n_native;        /* native children that are, or were, running */
uint32_t sync_process_handle(int pid, int native)
{
    struct sobj *o = malloc(sizeof *o);
    *o = (struct sobj){ .kind = S_PROCESS, .manual = 1, .pid = pid, .exit_code = 259, .native = native };
    if (native) native_pids[n_native++ & 15] = pid;
    pthread_t t; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_create(&t, &at, reap, o);
    return new_handle(H_SYNC, -1, o);
}
uint32_t sync_process_ended(uint32_t exit_code)   /* a child that has already been waited for */
{
    return make((struct sobj){ .kind = S_PROCESS, .manual = 1, .signaled = 1, .exit_code = exit_code });
}
static struct sobj *process_of(uint32_t h_) { struct handle *h = get_handle(h_, H_SYNC); struct sobj *o = h ? h->obj : NULL; return o && o->kind == S_PROCESS ? o : NULL; }
int sync_process_pid(uint32_t h) { struct sobj *o = process_of(h); return o ? o->pid : 0; }
FN(k_GetExitCodeProcess) { struct sobj *o = process_of(a[0]); if (!o) { set_err(6); return 0; } *(uint32_t *)P(a[1]) = o->exit_code; return 1; }
int sync_process_stop(uint32_t h)             /* ask a child to end; 0 when the handle is not a child */
{
    struct sobj *o = process_of(h);
    if (!o) return 0;
    if (!o->signaled) kill(o->pid, o->native ? SIGKILL : SIGTERM);      /* a native child is asked politely through its stop event first */
    return 1;
}
/* OpenEvent by name. Events are not shared between processes here, with one exception: a program that starts a
 * native Linux helper may open the helper's stop event, a name ending in "-<the helper's process id>". Setting
 * that event sends the helper SIGTERM, which is how a Linux program is asked to stop. */
FN(k_OpenEventW)
{
    const uint16_t *w = a[2] ? P(a[2]) : NULL; int n = 0, pid = 0, mul = 1;
    while (w && w[n]) n++;
    for (int i = n - 1; i >= 0 && w[i] >= '0' && w[i] <= '9' && mul < 100000000; i--, mul *= 10) pid += (w[i] - '0') * mul;
    for (int i = 0; pid && i < 16; i++)
        if (native_pids[i] == pid && !kill(pid, 0)) return make((struct sobj){ .kind = S_EVENT, .manual = 1, .stop_pid = pid });
    set_err(2); return 0;
}
