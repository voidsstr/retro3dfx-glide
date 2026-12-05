/*
** [retro3dfx voodoo2] v2trace.h - a flight recorder for Glide's init path.
**
** Set FX_V2_TRACE=<file> and every V2TRACE() line is APPENDED to that file and
** flushed to the disk before the call returns, so after a hang or a crash the
** last line in the file is the last step that completed. Unset = one
** GetEnvironmentVariable per call, nothing written.
**
** Header-only on purpose: pcilib (swlibs) and the cvg init/glide code are
** separate link units across the glide2x and glide3x builds, and this needs no
** new object in either. Every call opens, appends, flushes and closes - slow,
** and only ever used on the init/close path, never per triangle.
**
** Win9x-safe: CreateFileA / SetFilePointer / WriteFile / FlushFileBuffers /
** wvsprintfA only (all present on Windows 95).
*/
#ifndef V2TRACE_H
#define V2TRACE_H
#if defined(_WIN32) || defined(__WIN32__)
#include <windows.h>
#include <stdarg.h>

static void __attribute__((unused)) V2TRACE(const char *fmt, ...)
{
    char path[MAX_PATH], line[512];
    int n;
    DWORD w;
    HANDLE h;
    va_list ap;
    if (!GetEnvironmentVariableA("FX_V2_TRACE", path, sizeof path) || !path[0])
        return;
    n = wsprintfA(line, "%lu ", (unsigned long)GetTickCount());
    va_start(ap, fmt);
    n += wvsprintfA(line + n, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof line - 3) n = sizeof line - 3;
    line[n++] = '\r'; line[n++] = '\n';
    h = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                    OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    SetFilePointer(h, 0, NULL, FILE_END);
    WriteFile(h, line, (DWORD)n, &w, NULL);
    FlushFileBuffers(h);
    CloseHandle(h);
}
#else
#define V2TRACE(...) ((void)0)
#endif
#endif /* V2TRACE_H */
