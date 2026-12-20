/*
** [retro3dfx voodoo2] v2prof.h - FX_V2_PROF: where a Voodoo 2 game's frame
** time goes, sampled from inside Glide on a Windows 9x box that has no
** profiler.
**
**   FX_V2_PROF=C:\V2\prof.txt     output path (the folder must exist)
**   FX_V2_PROF_SWAPS=1200         optional: write the final profile at that
**                                 many grBufferSwap calls after the start
**                                 instead of at the shutdown
**   FX_V2_PROF_SKIP=170           optional: count nothing until that many
**                                 grBufferSwap calls after the start; the
**                                 ticks the gate would have counted before
**                                 then are reported as skipped=
**
** WHY: .243 is a Pentium 166, and every Glide title there is CPU-bound:
** Quake II runs the same frame rate at 640x480 and 800x600. A frame rate
** cannot say which part of the CPU time is the game, 3dfx's MiniGL, our
** Glide, DirectSound's mixer or the kernel.
**
** HOW: at the end of a successful grSstWinOpen (after the splash) the calling
** thread - the one that renders - becomes the target. A TIME_CRITICAL thread
** suspends it about once a millisecond, reads its EIP and resumes it. A
** sample counts only within V2PROF_GATE_MS of a grBufferSwap, so a game that
** draws nothing while it loads stays out. Every grSstWinClose writes a
** snapshot of the totals so far. The final profile is written at
** grGlideShutdown, at DLL detach, or at FX_V2_PROF_SWAPS, whichever comes
** first. It uses the format of our MesaFX ICD's fxprof.c:
**     # retrogl fxprof v1 samples=N idle=I dropped=D v16=S swaps=W ms=T ...
**     <eip> <count> <allocation base> <module path>
** so scripts/benchmarks/icdprof.py reads it: --dll for our Glide's symbols,
** --exports for any other DLL's export table.
**
** A LOAD THAT SWAPS IS NOT KEPT OUT BY THE GATE: Quake II's CL_PrepRefresh
** calls SCR_UpdateScreen once per model it registers (the map's inline
** models too), so a level load is a run of swaps with the pak reads between
** them. In the first VM profile (retro-agent voodoo-cleanroom/voodoo2/results/
** 20261220-003912_vm-prof1) that put 12.7 % of the samples in kernel32,
** nearly all on the returns of its ring-0 calls: 1,265 of 1,710 behind the
** VxDCall for VWIN32 0x002A0010, the Int 21h dispatch file I/O runs through.
** FX_V2_PROF_SKIP starts counting after the load's swaps.
**
** SAFETY: while the target is suspended, the sampler calls only kernel32
** (SuspendThread, GetThreadContext, ResumeThread) and writes a static table.
** It can never wait on a lock the suspended thread holds. On Windows 9x that
** includes the Win16Mutex, which a thread inside USER or GDI holds.
** CreateThread is given a thread-id pointer: Windows 95/98 refuse NULL with
** error 87. winmm's timeBeginPeriod is resolved with LoadLibrary, so Glide
** gains no import. With FX_V2_PROF unset, the hooks cost one
** GetEnvironmentVariable at the first open and one compare per swap.
**
** A sample in 16-bit code is counted as v16, not by address. That is a CS
** other than our flat code selector: USER and GDI thunks on Windows 9x.
**
** Header-only, like v2trace.h and v2shot.h. The pure helpers compile on any
** host, for retro-agent's tests/python/test_voodoo2_glide_fixes.py. The
** Win32 part is compiled in the one file that defines V2PROF_IMPL (gglide.c);
** the others see only its prototypes.
*/
#ifndef V2PROF_H
#define V2PROF_H

#define V2PROF_SLOTS   16384u  /* power of two; open addressing */
#define V2PROF_PROBES  64u
#define V2PROF_GATE_MS 100u    /* a sample counts only this soon after a swap */

typedef struct {
    unsigned long eip[V2PROF_SLOTS];   /* 0 = an empty slot */
    unsigned long cnt[V2PROF_SLOTS];
    unsigned long samples;             /* every counted sample, v16 and dropped included */
    unsigned long idle;                /* sampler ticks outside the swap gate */
    unsigned long dropped;             /* no free slot within V2PROF_PROBES */
    unsigned long v16;                 /* the target was in 16-bit code */
    unsigned long skipped;             /* inside the gate, before FX_V2_PROF_SKIP swaps */
} v2prof_table;

/* the slot an address starts probing from (the same on a 32- or 64-bit host) */
static unsigned long __attribute__((unused))
v2prof_hash(unsigned long eip)
{
    return (((eip & 0xffffffffUL) * 2654435761UL) & 0xffffffffUL) >> 16;
}

/* count one sample at eip. 1 = counted by address; 0 = no room within the
 * probes (t->dropped++). EIP 0 cannot be told from an empty slot, so it is
 * counted as dropped. */
static int __attribute__((unused))
v2prof_add(v2prof_table *t, unsigned long eip)
{
    unsigned long h = v2prof_hash(eip), i;
    if (eip) {
        for (i = 0; i < V2PROF_PROBES; i++) {
            unsigned long k = (h + i) & (V2PROF_SLOTS - 1u);
            if (t->eip[k] == eip) { t->cnt[k]++; return 1; }
            if (t->eip[k] == 0)   { t->eip[k] = eip; t->cnt[k] = 1; return 1; }
        }
    }
    t->dropped++;
    return 0;
}

/* does a sample taken at tick `now` count? `seen` = a swap has happened since
 * the profile started. Tick counts are 32-bit and wrap. */
static int __attribute__((unused))
v2prof_gate(unsigned long now, unsigned long lastswap, int seen)
{
    return seen && ((now - lastswap) & 0xffffffffUL) <= V2PROF_GATE_MS;
}

/* what one sampler tick is: outside the gate (idle), inside it but before
 * `skip` swaps since the start (skipped), or a sample to take. skip 0 = take
 * every tick the gate lets through, as before FX_V2_PROF_SKIP existed. */
#define V2PROF_TICK_IDLE    0
#define V2PROF_TICK_SAMPLE  1
#define V2PROF_TICK_SKIPPED 2
static int __attribute__((unused))
v2prof_tick(unsigned long now, unsigned long lastswap, int seen,
            unsigned long swaps, unsigned long skip)
{
    if (!v2prof_gate(now, lastswap, seen)) return V2PROF_TICK_IDLE;
    return swaps < skip ? V2PROF_TICK_SKIPPED : V2PROF_TICK_SAMPLE;
}

/* "1200" -> 1200; 0 for no number, and the value stops growing at 10^8 */
static unsigned long __attribute__((unused))
v2prof_parse_ulong(const char *s)
{
    unsigned long v = 0;
    if (!s) return 0;
    while (*s == ' ') s++;
    while (*s >= '0' && *s <= '9') {
        if (v < 100000000UL) v = v * 10UL + (unsigned long)(*s - '0');
        s++;
    }
    return v;
}

#if defined(_WIN32) || defined(__WIN32__)
#include <windows.h>

void v2prof_open(void);                 /* end of a successful grSstWinOpen */
void v2prof_swap(void);                 /* every grBufferSwap */
void v2prof_snapshot(const char *why);  /* grSstWinClose: write, keep sampling */
void v2prof_close(const char *why);     /* grGlideShutdown, DLL detach: stop and write */

#ifdef V2PROF_IMPL
static v2prof_table v2prof_t;
static volatile LONG v2prof_run, v2prof_seen;
static volatile DWORD v2prof_lastswap, v2prof_swaps;   /* both read by the sampler */
static DWORD v2prof_stop_at, v2prof_skip, v2prof_t0;
static HANDLE v2prof_target, v2prof_thread;
static unsigned short v2prof_cs;
static int v2prof_state;                /* 0 not looked, 1 sampling, 2 off or done */
static char v2prof_path[MAX_PATH];
static FARPROC v2prof_tep;

static DWORD WINAPI
v2prof_main(LPVOID unused)
{
    CONTEXT c;
    (void)unused;
    while (v2prof_run) {
        Sleep(1);
        if (!v2prof_run) break;
        switch (v2prof_tick(GetTickCount(), v2prof_lastswap, v2prof_seen,
                            v2prof_swaps, v2prof_skip)) {
        case V2PROF_TICK_IDLE:    v2prof_t.idle++;    continue;
        case V2PROF_TICK_SKIPPED: v2prof_t.skipped++; continue;
        }
        if (SuspendThread(v2prof_target) == (DWORD)-1)
            break;                          /* the thread is gone */
        c.ContextFlags = CONTEXT_CONTROL;
        if (GetThreadContext(v2prof_target, &c)) {
            if ((unsigned short)c.SegCs != v2prof_cs) v2prof_t.v16++;
            else v2prof_add(&v2prof_t, (unsigned long)c.Eip);
            v2prof_t.samples++;
        }
        ResumeThread(v2prof_target);
    }
    return 0;
}

static void
v2prof_write(const char *why, int final)
{
    HANDLE f;
    DWORD k, n = 0, w;
    char line[MAX_PATH + 96];
    int len;
    f = CreateFileA(v2prof_path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        V2TRACE("FX_V2_PROF: cannot write %s (%lu)", v2prof_path, (unsigned long)GetLastError());
        return;
    }
    len = wsprintfA(line, "# retrogl fxprof v1 samples=%lu idle=%lu dropped=%lu v16=%lu"
                    " swaps=%lu ms=%lu skip=%lu skipped=%lu src=v2prof why=%s%s\r\n",
                    v2prof_t.samples, v2prof_t.idle, v2prof_t.dropped, v2prof_t.v16,
                    (unsigned long)v2prof_swaps, (unsigned long)(GetTickCount() - v2prof_t0),
                    (unsigned long)v2prof_skip, v2prof_t.skipped,
                    why, final ? "" : " snapshot");
    WriteFile(f, line, (DWORD)len, &w, NULL);
    for (k = 0; k < V2PROF_SLOTS; k++) {
        MEMORY_BASIC_INFORMATION mbi;
        char mod[MAX_PATH];
        unsigned long base = 0;
        if (!v2prof_t.eip[k]) continue;
        mod[0] = '\0';
        if (VirtualQuery((LPCVOID)v2prof_t.eip[k], &mbi, sizeof mbi) && mbi.AllocationBase) {
            base = (unsigned long)mbi.AllocationBase;
            if (!GetModuleFileNameA((HMODULE)mbi.AllocationBase, mod, sizeof mod)) mod[0] = '\0';
        }
        len = wsprintfA(line, "%08lx %lu %08lx %s\r\n", v2prof_t.eip[k], v2prof_t.cnt[k],
                        base, mod[0] ? mod : "?");
        WriteFile(f, line, (DWORD)len, &w, NULL);
        n++;
    }
    CloseHandle(f);
    V2TRACE("FX_V2_PROF: %s %lu addresses, %lu samples (%lu idle, %lu 16-bit, %lu dropped,"
            " %lu skipped), %lu swaps -> %s", final ? "wrote" : "snapshot", (unsigned long)n,
            v2prof_t.samples, v2prof_t.idle, v2prof_t.v16, v2prof_t.dropped, v2prof_t.skipped,
            (unsigned long)v2prof_swaps, v2prof_path);
}

void
v2prof_open(void)
{
    char buf[32];
    DWORD tid;
    HMODULE winmm;
    unsigned short cs;
    if (v2prof_state) return;               /* once per process */
    v2prof_state = 2;
    if (!GetEnvironmentVariableA("FX_V2_PROF", v2prof_path, sizeof v2prof_path) || !v2prof_path[0])
        return;
    if (GetEnvironmentVariableA("FX_V2_PROF_SWAPS", buf, sizeof buf))
        v2prof_stop_at = v2prof_parse_ulong(buf);
    if (GetEnvironmentVariableA("FX_V2_PROF_SKIP", buf, sizeof buf))
        v2prof_skip = v2prof_parse_ulong(buf);
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(),
                         &v2prof_target, THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT |
                         THREAD_QUERY_INFORMATION, FALSE, 0)) {
        V2TRACE("FX_V2_PROF: DuplicateHandle failed (%lu) - no profile", (unsigned long)GetLastError());
        return;
    }
    __asm__ __volatile__("movw %%cs, %0" : "=r"(cs));
    v2prof_cs = cs;
    winmm = LoadLibraryA("winmm.dll");      /* a 1 ms Sleep needs the 1 ms timer */
    if (winmm) {
        FARPROC b = GetProcAddress(winmm, "timeBeginPeriod");
        v2prof_tep = GetProcAddress(winmm, "timeEndPeriod");
        if (b) ((UINT (WINAPI *)(UINT))b)(1);
    }
    v2prof_run = 1;
    v2prof_t0 = GetTickCount();
    v2prof_thread = CreateThread(NULL, 0, v2prof_main, NULL, 0, &tid);
    if (!v2prof_thread) {
        v2prof_run = 0;
        V2TRACE("FX_V2_PROF: CreateThread failed (%lu) - no profile", (unsigned long)GetLastError());
        return;
    }
    SetThreadPriority(v2prof_thread, THREAD_PRIORITY_TIME_CRITICAL);
    v2prof_state = 1;
    V2TRACE("FX_V2_PROF: sampling thread %lu (cs %04x) -> %s, final profile at %s",
            (unsigned long)GetCurrentThreadId(), (unsigned)cs, v2prof_path,
            v2prof_stop_at ? "FX_V2_PROF_SWAPS" : "the shutdown");
    if (v2prof_stop_at) V2TRACE("  FX_V2_PROF_SWAPS=%lu", (unsigned long)v2prof_stop_at);
    if (v2prof_skip) V2TRACE("  FX_V2_PROF_SKIP=%lu: nothing counts before that swap",
                             (unsigned long)v2prof_skip);
}

void
v2prof_swap(void)
{
    if (v2prof_state != 1) return;
    v2prof_lastswap = GetTickCount();
    v2prof_seen = 1;
    if (++v2prof_swaps == v2prof_stop_at) v2prof_close("FX_V2_PROF_SWAPS");
}

void
v2prof_snapshot(const char *why)
{
    if (v2prof_state == 1) v2prof_write(why, 0);
}

void
v2prof_close(const char *why)
{
    if (v2prof_state != 1) return;
    v2prof_state = 2;
    v2prof_run = 0;
    if (v2prof_thread) {
        WaitForSingleObject(v2prof_thread, 500);
        CloseHandle(v2prof_thread);
        v2prof_thread = NULL;
    }
    if (v2prof_tep) ((UINT (WINAPI *)(UINT))v2prof_tep)(1);
    v2prof_write(why, 1);
}
#endif /* V2PROF_IMPL */
#endif /* _WIN32 */
#endif /* V2PROF_H */
