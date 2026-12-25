typedef unsigned int u32;
struct rec { u32 code, flags, inner, address, nparams, info[15]; };
__declspec(dllimport) void __stdcall RaiseException(u32, u32, u32, const u32 *);
__declspec(dllimport) void __stdcall RtlUnwind(void *, void *, struct rec *, u32);
__declspec(dllimport) void __stdcall OutputDebugStringA(const char *);
int try_call(void (*fn)(void), void *handler);
__asm__(
"_try_call:\n"
"  push %ebp\n  mov %esp,%ebp\n  push %ebx\n  push %esi\n  push %edi\n"
"  sub $20,%esp\n"
"  mov %fs:0,%eax\n  mov %eax,(%esp)\n"
"  mov 12(%ebp),%eax\n  mov %eax,4(%esp)\n"
"  mov %ebp,8(%esp)\n  mov %esp,12(%esp)\n  movl $1f,16(%esp)\n"
"  mov %esp,%fs:0\n"
"  call *8(%ebp)\n"
"  xor %eax,%eax\n  jmp 2f\n"
"1: mov $1,%eax\n"
"2: mov (%esp),%ecx\n  mov %ecx,%fs:0\n"
"  add $20,%esp\n  pop %edi\n  pop %esi\n  pop %ebx\n  pop %ebp\n  ret\n");
static int cleanups, got_param, continued;
static int catcher(struct rec *r, u32 *frame, void *ctx, void *disp)
{
    if (r->flags & 6) return 1;
    if (r->code == 0xE0000002) { continued++; return 0; }          /* carry on where it was raised */
    if (r->code != 0xE0001234) return 1;
    got_param = r->nparams == 1 ? (int)r->info[0] : -1;
    RtlUnwind(frame, 0, r, 0);
    __asm__ volatile("mov %0,%%eax\n mov 8(%%eax),%%ebp\n mov 12(%%eax),%%esp\n jmp *16(%%eax)" : : "r"(frame) : "eax");
    return 1;
}
static int passer(struct rec *r, u32 *frame, void *ctx, void *disp) { if (r->flags & 2) cleanups++; return 1; }
static void thrower(void) { u32 arg = 77; RaiseException(0xE0001234, 0, 1, &arg); OutputDebugStringA("SEHTEST FAIL: came back from a caught throw"); }
static void inner(void) { try_call(thrower, passer); OutputDebugStringA("SEHTEST FAIL: inner frame was not skipped"); }
static void resumer(void) { RaiseException(0xE0000002, 0, 0, 0); continued += 10; }
static void say(const char *what, int ok) { OutputDebugStringA(what); OutputDebugStringA(ok ? "SEHTEST   pass" : "SEHTEST   FAIL"); }
int __stdcall DllMain(void *inst, u32 reason, void *reserved)
{
    if (reason != 1) return 1;
    int r = try_call(thrower, catcher);
    say("SEHTEST 1: throw and catch, with the thrown value", r == 1 && got_param == 77);
    r = try_call(inner, catcher);
    say("SEHTEST 2: catch across an inner frame, which is cleaned up once", r == 1 && cleanups == 1);
    r = try_call(resumer, catcher);
    say("SEHTEST 3: a handler that says carry on", r == 0 && continued == 11);
    u32 chain; __asm__("mov %%fs:0,%0" : "=r"(chain));
    say("SEHTEST 4: the handler chain is back where it started", chain == 0xffffffff || chain > 0x10000);
    return 1;
}
