/*
** [retro3dfx voodoo2] v2tgt.h - FX_V2_TGT: what the game's own timer calls cost on Windows 9x,
** counted call by call, and an A/B arm that answers the dearest one from the TSC.
**
**   FX_V2_TGT=count   at the end of the first successful grSstWinOpen, point the import slots
**                     that the process's NON-SYSTEM modules (the game, its renderer, the MiniGL,
**                     this Glide) hold for timeGetTime, QueryPerformanceCounter and GetTickCount
**                     at counting wrappers: each call still goes to Windows, and its RDTSC
**                     clocks are added up per caller module. FX_V2_TRACE gets the report at
**                     grGlideShutdown or DLL detach - which also put every slot back.
**   FX_V2_TGT=fast    the same counting, and timeGetTime is answered from the TSC instead:
**                     calibrated against the real timeGetTime over the first second, re-anchored
**                     to it once a second, never running backwards. An A/B arm, NOT a default.
**   FX_V2_TGT_SKIP=N  the report's per-frame block starts at swap N (a level load's swaps call
**                     the timers in their own pattern)
**
** WHY (2026-12-21, .243 - P54C 166, Windows 98 SE): every FX_V2_PROF profile of Quake II puts
** 3.0-3.6 % of the render thread on ONE address, the instruction after the VxDCall inside
** WINMM's timeGetTime (bfdf62ca). scripts/fleet/win9x/timer9x measured that call at 2008
** clocks (12 us) against 24 for GetTickCount and 777 for QueryPerformanceCounter. 3.4 % of a
** 39 ms frame at 12 us a call would be ~110 calls a frame, where Quake II's source has a
** handful - and a sampler that reads EIP can only see a thread inside a VxD at the VxD call's
** return. Counting the calls answers it; the fast arm measures what removing it is worth.
**
** SAFETY: unset = one GetEnvironmentVariable at the first open and one compare per swap,
** nothing patched. Modules under the Windows or system directory are never touched, nor is
** anything in shared memory (Windows 9x system DLLs live above 2 GB). Every slot written is
** recorded with its old value and restored before this DLL can unload - DLL detach calls
** v2tgt_close before anything else. Toolhelp32 is resolved with GetProcAddress: the Glide
** gains no import. The wrappers call the real functions through pointers taken from
** GetProcAddress, never through a slot, so patching our own imports cannot recurse.
**
** Header-only, like v2prof.h. The pure helpers compile on any host, for retro-agent's
** tests/python/test_voodoo2_glide_fixes.py; the Win32 part is compiled in the one file
** that defines V2TGT_IMPL (gglide.c).
*/
#ifndef V2TGT_H
#define V2TGT_H

#define V2TGT_NFN   3u       /* timeGetTime, QueryPerformanceCounter, GetTickCount */
#define V2TGT_NMOD  8u       /* modules patched; index V2TGT_NMOD = "a caller in none of them" */
#define V2TGT_NSLOT 32u
#define V2TGT_CAL_MS 1000u   /* fast: calibrate over this much real time, then re-anchor as often */

/* case-insensitive equality, no CRT */
static int __attribute__((unused))
v2tgt_ieq(const char *a, const char *b)
{
    if (!a || !b) return 0;
    for (;; a++, b++) {
        char x = *a, y = *b;
        if (x >= 'a' && x <= 'z') x = (char)(x - 32);
        if (y >= 'a' && y <= 'z') y = (char)(y - 32);
        if (x != y) return 0;
        if (!x) return 1;
    }
}

/* FX_V2_TGT: 0 off, 1 count, 2 fast. Anything else is off. */
static int __attribute__((unused))
v2tgt_mode_parse(const char *s)
{
    if (v2tgt_ieq(s, "count")) return 1;
    if (v2tgt_ieq(s, "fast")) return 2;
    return 0;
}

/* path lies inside dir (case-insensitive; dir with or without a trailing backslash) */
static int __attribute__((unused))
v2tgt_under(const char *path, const char *dir)
{
    unsigned long n = 0;
    if (!path || !dir || !dir[0]) return 0;
    while (dir[n]) n++;
    if (dir[n - 1] == '\\' || dir[n - 1] == '/') n--;
    {
        unsigned long i;
        for (i = 0; i < n; i++) {
            char x = path[i], y = dir[i];
            if (!x) return 0;
            if (x >= 'a' && x <= 'z') x = (char)(x - 32);
            if (y >= 'a' && y <= 'z') y = (char)(y - 32);
            if (x == '/') x = '\\';
            if (y == '/') y = '\\';
            if (x != y) return 0;
        }
        return path[n] == '\\' || path[n] == '/';
    }
}

/* the value fast mode hands out: never below the last one (a timeGetTime value wraps at 2^32) */
static unsigned long __attribute__((unused))
v2tgt_monotonic(unsigned long last, unsigned long v)
{
    return ((v - last) & 0x80000000UL) ? (last & 0xffffffffUL) : (v & 0xffffffffUL);
}

/* ms from an anchor: delta clocks (< 2^32 by construction: re-anchored every V2TGT_CAL_MS) */
static unsigned long __attribute__((unused))
v2tgt_ms(unsigned long delta, unsigned long clk_per_ms)
{
    return clk_per_ms ? delta / clk_per_ms : 0;
}

/* x * 100 / y without overflow for counts and clocks that fit in 32 bits; 0 for y == 0 */
static unsigned long __attribute__((unused))
v2tgt_x100(unsigned long long x, unsigned long long y)
{
    return y ? (unsigned long)((x * 100ULL) / y) : 0;
}

#if defined(_WIN32) || defined(__WIN32__)
void v2tgt_open(void);                  /* end of a successful grSstWinOpen */
void v2tgt_swap(void);                  /* every grBufferSwap */
void v2tgt_close(const char *why);      /* grGlideShutdown, DLL detach: report, put the slots back */

#ifdef V2TGT_IMPL
#include <tlhelp32.h>

typedef DWORD (WINAPI *v2tgt_dw_fn)(void);
typedef BOOL (WINAPI *v2tgt_qpc_fn)(LARGE_INTEGER *);

static const char *const v2tgt_name[V2TGT_NFN] = { "timeGetTime", "QueryPerformanceCounter", "GetTickCount" };
static const char *const v2tgt_dll[V2TGT_NFN] = { "WINMM.DLL", "KERNEL32.DLL", "KERNEL32.DLL" };

static int v2tgt_state;                 /* 0 not looked, 1 patched, 2 off or done */
static int v2tgt_mode;
static FARPROC v2tgt_real[V2TGT_NFN];
static struct { unsigned long base, end; char name[24]; } v2tgt_mod[V2TGT_NMOD];
static unsigned v2tgt_nmod;
static struct { DWORD *slot; DWORD old; unsigned fn; } v2tgt_slot[V2TGT_NSLOT];
static unsigned v2tgt_nslot;
static unsigned long v2tgt_calls[V2TGT_NFN][V2TGT_NMOD + 1];
static unsigned long long v2tgt_clk[V2TGT_NFN][V2TGT_NMOD + 1];
static unsigned long v2tgt_swaps, v2tgt_skip, v2tgt_lastswap_n;
static unsigned long v2tgt_calls0[V2TGT_NFN];
static unsigned long long v2tgt_clk0[V2TGT_NFN];
static unsigned long long v2tgt_tsc0, v2tgt_tsc_last;
/* fast mode */
static unsigned long long v2tgt_cal_tsc, v2tgt_anchor_tsc;
static DWORD v2tgt_cal_ms, v2tgt_anchor_ms, v2tgt_last;
static unsigned long v2tgt_cpm;         /* TSC clocks per ms; 0 = still calibrating */
static unsigned long v2tgt_reanchors, v2tgt_maxerr, v2tgt_held;

static __inline__ unsigned long long
v2tgt_rdtsc(void)
{
    unsigned long lo, hi;
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
    return ((unsigned long long)hi << 32) | lo;
}

static void
v2tgt_count(unsigned fn, unsigned long ra, unsigned long long clk)
{
    unsigned m;
    for (m = 0; m < v2tgt_nmod; m++)
        if (ra >= v2tgt_mod[m].base && ra < v2tgt_mod[m].end) break;
    v2tgt_calls[fn][m]++;
    v2tgt_clk[fn][m] += clk;
}

/* fast arm: the real clock for the first V2TGT_CAL_MS, then the TSC between once-a-second anchors */
static DWORD
v2tgt_fast(unsigned long long now)
{
    DWORD r;
    if (!v2tgt_cpm) {
        r = ((v2tgt_dw_fn)v2tgt_real[0])();
        if (!v2tgt_cal_tsc) { v2tgt_cal_tsc = now; v2tgt_cal_ms = r; }
        else if (r - v2tgt_cal_ms >= V2TGT_CAL_MS) {
            v2tgt_cpm = (unsigned long)((now - v2tgt_cal_tsc) / (unsigned long long)(r - v2tgt_cal_ms));
            v2tgt_anchor_tsc = now;
            v2tgt_anchor_ms = r;
        }
    } else {
        unsigned long long d = now - v2tgt_anchor_tsc;
        if (d >= (unsigned long long)v2tgt_cpm * V2TGT_CAL_MS) {
            DWORD est = v2tgt_anchor_ms + (DWORD)(d / v2tgt_cpm);
            unsigned long err;
            r = ((v2tgt_dw_fn)v2tgt_real[0])();
            err = (unsigned long)((long)(est - r) < 0 ? r - est : est - r);
            if (err > v2tgt_maxerr) v2tgt_maxerr = err;
            /* refine the rate over everything since the calibration began */
            if (r - v2tgt_cal_ms) v2tgt_cpm = (unsigned long)((now - v2tgt_cal_tsc) /
                                                              (unsigned long long)(r - v2tgt_cal_ms));
            v2tgt_anchor_tsc = now;
            v2tgt_anchor_ms = r;
            v2tgt_reanchors++;
        } else
            r = v2tgt_anchor_ms + (DWORD)(d <= 0xffffffffULL ? v2tgt_ms((unsigned long)d, v2tgt_cpm)
                                                             : (unsigned long)(d / v2tgt_cpm));
    }
    if (v2tgt_last && v2tgt_monotonic(v2tgt_last, r) != r) v2tgt_held++;
    r = v2tgt_last ? (DWORD)v2tgt_monotonic(v2tgt_last, r) : r;
    v2tgt_last = r;
    return r;
}

static DWORD WINAPI
v2tgt_w_tgt(void)
{
    unsigned long long a = v2tgt_rdtsc();
    DWORD r = v2tgt_mode == 2 ? v2tgt_fast(a) : ((v2tgt_dw_fn)v2tgt_real[0])();
    v2tgt_count(0, (unsigned long)__builtin_return_address(0), v2tgt_rdtsc() - a);
    return r;
}

static BOOL WINAPI
v2tgt_w_qpc(LARGE_INTEGER *p)
{
    unsigned long long a = v2tgt_rdtsc();
    BOOL r = ((v2tgt_qpc_fn)v2tgt_real[1])(p);
    v2tgt_count(1, (unsigned long)__builtin_return_address(0), v2tgt_rdtsc() - a);
    return r;
}

static DWORD WINAPI
v2tgt_w_gtc(void)
{
    unsigned long long a = v2tgt_rdtsc();
    DWORD r = ((v2tgt_dw_fn)v2tgt_real[2])();
    v2tgt_count(2, (unsigned long)__builtin_return_address(0), v2tgt_rdtsc() - a);
    return r;
}

static void
v2tgt_patch_module(unsigned char *base)
{
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    IMAGE_NT_HEADERS *nt;
    IMAGE_IMPORT_DESCRIPTOR *d;
    DWORD rva;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return;
    rva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
    if (!rva || !nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].Size) return;
    for (d = (IMAGE_IMPORT_DESCRIPTOR *)(base + rva); d->Name; d++) {
        const char *dll = (const char *)(base + d->Name);
        IMAGE_THUNK_DATA32 *iat = (IMAGE_THUNK_DATA32 *)(base + d->FirstThunk);
        IMAGE_THUNK_DATA32 *in = d->OriginalFirstThunk ? (IMAGE_THUNK_DATA32 *)(base + d->OriginalFirstThunk) : NULL;
        unsigned i, fn;
        for (i = 0; iat[i].u1.Function; i++) {
            for (fn = 0; fn < V2TGT_NFN; fn++) {
                int hit;
                if (!v2tgt_real[fn] || !v2tgt_ieq(dll, v2tgt_dll[fn])) continue;
                if (in && !(in[i].u1.Ordinal & IMAGE_ORDINAL_FLAG32))
                    hit = v2tgt_ieq((const char *)((IMAGE_IMPORT_BY_NAME *)(base + in[i].u1.AddressOfData))->Name,
                                    v2tgt_name[fn]);
                else
                    hit = iat[i].u1.Function == (DWORD)v2tgt_real[fn];
                if (!hit) continue;
                if (v2tgt_nslot < V2TGT_NSLOT) {
                    DWORD *slot = (DWORD *)&iat[i].u1.Function, op;
                    static const FARPROC wrap[V2TGT_NFN] = {
                        (FARPROC)v2tgt_w_tgt, (FARPROC)v2tgt_w_qpc, (FARPROC)v2tgt_w_gtc };
                    if (VirtualProtect(slot, sizeof *slot, PAGE_READWRITE, &op)) {
                        v2tgt_slot[v2tgt_nslot].slot = slot;
                        v2tgt_slot[v2tgt_nslot].old = *slot;
                        v2tgt_slot[v2tgt_nslot].fn = fn;
                        v2tgt_nslot++;
                        *slot = (DWORD)wrap[fn];
                        VirtualProtect(slot, sizeof *slot, op, &op);
                    } else
                        V2TRACE("FX_V2_TGT: VirtualProtect refused a %s slot (%lu)", v2tgt_name[fn],
                                (unsigned long)GetLastError());
                }
                break;
            }
        }
    }
}

static void
v2tgt_unpatch(void)
{
    unsigned k;
    for (k = 0; k < v2tgt_nslot; k++) {
        DWORD op;
        if (VirtualProtect(v2tgt_slot[k].slot, sizeof(DWORD), PAGE_READWRITE, &op)) {
            *v2tgt_slot[k].slot = v2tgt_slot[k].old;
            VirtualProtect(v2tgt_slot[k].slot, sizeof(DWORD), op, &op);
        } else
            V2TRACE("FX_V2_TGT: could not put back a %s slot (%lu)", v2tgt_name[v2tgt_slot[k].fn],
                    (unsigned long)GetLastError());
    }
    v2tgt_nslot = 0;
}

void
v2tgt_open(void)
{
    char buf[32], windir[MAX_PATH], sysdir[MAX_PATH];
    HMODULE k32, mm, self = NULL;
    MEMORY_BASIC_INFORMATION mbi;
    typedef HANDLE (WINAPI *snap_fn)(DWORD, DWORD);
    typedef BOOL (WINAPI *mod_fn)(HANDLE, MODULEENTRY32 *);
    snap_fn snap;
    mod_fn first, next;
    if (v2tgt_state) return;                /* once per load of this DLL */
    v2tgt_state = 2;
    if (!GetEnvironmentVariableA("FX_V2_TGT", buf, sizeof buf)) return;
    v2tgt_mode = v2tgt_mode_parse(buf);
    if (!v2tgt_mode) { V2TRACE("FX_V2_TGT=%s: not count or fast - nothing patched", buf); return; }
    if (GetEnvironmentVariableA("FX_V2_TGT_SKIP", buf, sizeof buf)) {
        const char *p = buf;
        while (*p >= '0' && *p <= '9' && v2tgt_skip < 100000000UL) v2tgt_skip = v2tgt_skip * 10 + (unsigned long)(*p++ - '0');
    }
    k32 = GetModuleHandleA("KERNEL32.DLL");
    mm = GetModuleHandleA("WINMM.DLL");     /* not loaded = no module of this process imports it */
    v2tgt_real[0] = mm ? GetProcAddress(mm, "timeGetTime") : NULL;
    v2tgt_real[1] = GetProcAddress(k32, "QueryPerformanceCounter");
    v2tgt_real[2] = GetProcAddress(k32, "GetTickCount");
    if (VirtualQuery((LPCVOID)v2tgt_open, &mbi, sizeof mbi)) self = (HMODULE)mbi.AllocationBase;
    windir[0] = sysdir[0] = '\0';
    GetWindowsDirectoryA(windir, sizeof windir);
    GetSystemDirectoryA(sysdir, sizeof sysdir);
    snap = (snap_fn)GetProcAddress(k32, "CreateToolhelp32Snapshot");
    first = (mod_fn)GetProcAddress(k32, "Module32First");
    next = (mod_fn)GetProcAddress(k32, "Module32Next");
    if (snap && first && next) {
        HANDLE h = snap(TH32CS_SNAPMODULE, 0);
        if (h != INVALID_HANDLE_VALUE) {
            MODULEENTRY32 me;
            BOOL ok;
            me.dwSize = sizeof me;
            for (ok = first(h, &me); ok && v2tgt_nmod < V2TGT_NMOD; me.dwSize = sizeof me, ok = next(h, &me)) {
                unsigned long b = (unsigned long)me.modBaseAddr;
                int mine = (HMODULE)me.hModule == self;
                if (!mine && (v2tgt_under(me.szExePath, windir) || v2tgt_under(me.szExePath, sysdir) ||
                              b >= 0x80000000UL))
                    continue;
                v2tgt_mod[v2tgt_nmod].base = b;
                v2tgt_mod[v2tgt_nmod].end = b + me.modBaseSize;
                lstrcpynA(v2tgt_mod[v2tgt_nmod].name, me.szModule, sizeof v2tgt_mod[0].name);
                v2tgt_nmod++;
                v2tgt_patch_module((unsigned char *)me.modBaseAddr);
            }
            CloseHandle(h);
        }
    } else {                                /* no Toolhelp32 (NT 4): the game's exe alone */
        HMODULE exe = GetModuleHandleA(NULL);
        IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)((unsigned char *)exe + ((IMAGE_DOS_HEADER *)exe)->e_lfanew);
        v2tgt_mod[0].base = (unsigned long)exe;
        v2tgt_mod[0].end = (unsigned long)exe + nt->OptionalHeader.SizeOfImage;
        lstrcpynA(v2tgt_mod[0].name, "exe", sizeof v2tgt_mod[0].name);
        v2tgt_nmod = 1;
        v2tgt_patch_module((unsigned char *)exe);
    }
    v2tgt_state = 1;
    V2TRACE("FX_V2_TGT=%s: %u import slot(s) in %u module(s), report from swap %lu",
            v2tgt_mode == 2 ? "fast" : "count", v2tgt_nslot, v2tgt_nmod, v2tgt_skip);
    {
        unsigned m;
        for (m = 0; m < v2tgt_nmod; m++)
            V2TRACE("  module %u: %s %08lx-%08lx", m, v2tgt_mod[m].name, v2tgt_mod[m].base, v2tgt_mod[m].end);
    }
}

void
v2tgt_swap(void)
{
    unsigned fn;
    if (v2tgt_state != 1) return;
    v2tgt_swaps++;
    if (v2tgt_swaps == v2tgt_skip || (!v2tgt_skip && v2tgt_swaps == 1)) {
        for (fn = 0; fn < V2TGT_NFN; fn++) {
            unsigned m;
            v2tgt_calls0[fn] = 0;
            v2tgt_clk0[fn] = 0;
            for (m = 0; m <= V2TGT_NMOD; m++) { v2tgt_calls0[fn] += v2tgt_calls[fn][m]; v2tgt_clk0[fn] += v2tgt_clk[fn][m]; }
        }
        v2tgt_tsc0 = v2tgt_rdtsc();
    }
    v2tgt_tsc_last = v2tgt_rdtsc();
    v2tgt_lastswap_n = v2tgt_swaps;
}

void
v2tgt_close(const char *why)
{
    unsigned fn, m;
    unsigned long frames;
    unsigned long long span;
    if (v2tgt_state != 1) return;
    v2tgt_state = 2;
    v2tgt_unpatch();                        /* first: nothing may call into a wrapper after this */
    frames = v2tgt_lastswap_n > (v2tgt_skip ? v2tgt_skip : 1) ? v2tgt_lastswap_n - (v2tgt_skip ? v2tgt_skip : 1) : 0;
    span = frames ? v2tgt_tsc_last - v2tgt_tsc0 : 0;
    V2TRACE("FX_V2_TGT report (%s, mode %s): %lu swaps; from swap %lu: %lu frames, %lu kclk a frame",
            why, v2tgt_mode == 2 ? "fast" : "count", v2tgt_swaps, v2tgt_skip ? v2tgt_skip : 1UL, frames,
            frames ? (unsigned long)(span / frames / 1000ULL) : 0UL);
    for (fn = 0; fn < V2TGT_NFN; fn++) {
        unsigned long long calls = 0, clk = 0;
        char by[200];
        int n = 0;
        for (m = 0; m <= V2TGT_NMOD; m++) {
            calls += v2tgt_calls[fn][m];
            clk += v2tgt_clk[fn][m];
            if (v2tgt_calls[fn][m] && n < (int)sizeof by - 48)
                n += wsprintfA(by + n, " %s %lu", m < v2tgt_nmod ? v2tgt_mod[m].name : "other",
                               v2tgt_calls[fn][m]);
        }
        by[n] = '\0';
        V2TRACE("  %s: %lu calls, mean %lu clk;%s", v2tgt_name[fn], (unsigned long)calls,
                calls ? (unsigned long)(clk / calls) : 0UL, n ? by : " none");
        if (frames) {
            unsigned long long fc = calls - v2tgt_calls0[fn], fk = clk - v2tgt_clk0[fn];
            V2TRACE("    a frame: %lu.%02lu calls, %lu clk = %lu.%02lu %% of the frame",
                    v2tgt_x100(fc, frames) / 100, v2tgt_x100(fc, frames) % 100,
                    (unsigned long)(fk / frames), v2tgt_x100(fk * 100ULL, span) / 100,
                    v2tgt_x100(fk * 100ULL, span) % 100);
        }
    }
    if (v2tgt_mode == 2)
        V2TRACE("  fast: %lu clk/ms, %lu re-anchors, worst disagreement %lu ms, %lu answers held back",
                v2tgt_cpm, v2tgt_reanchors, v2tgt_maxerr, v2tgt_held);
}
#endif /* V2TGT_IMPL */
#endif /* _WIN32 */
#endif /* V2TGT_H */
