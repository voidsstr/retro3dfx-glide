/*
** [retro3dfx voodoo2] v2shot.h - FX_V2_SHOT: photograph what the Voodoo 2
** renders, from inside Glide, at chosen buffer swaps.
**
**   FX_V2_SHOT=C:\V2\q2             path prefix (the folder must exist)
**   FX_V2_SHOT_SWAPS=30,300,900     which grBufferSwap calls, counted from 1
**                                   per process (the splash's swaps count
**                                   too: it plays ~100 frames at 60 Hz)
**
** At each listed swap the BACK buffer - the frame about to be shown - is read
** with grLfbReadRegion (always top-down, RGB 565) and written as
** <prefix>_<swap>.bmp, 24-bit, bottom-up. A capture costs one LFB read of the
** whole screen (a fraction of a second over PCI), so never time a benchmark
** run that has FX_V2_SHOT set.
**
** WHAT IT CANNOT SEE: the Voodoo 2 video unit's filter (the 4x1 / 2x2 "box
** filter" that softens dithering) and its gamma table sit AFTER the frame
** buffer. This is the frame before them - the same class of limit as the V5's
** fbshot without --clut. Say so with every capture.
**
** Header-only, like v2trace.h: the pure helpers below compile on any host so
** retro-agent's tests/native/test_v2shot.c can run them; the Win32 part needs
** only kernel32 (CreateFileA/WriteFile/GetEnvironmentVariableA) and msvcrt's
** malloc/free, all present on Windows 95.
*/
#ifndef V2SHOT_H
#define V2SHOT_H

#define V2SHOT_MAX_SWAPS 32

/* "30,300, 900" -> {30,300,900}; stops at the first non-number. Returns the
 * count stored (at most max). Zero and duplicates are kept as given. */
static unsigned __attribute__((unused))
v2shot_parse_list(const char *s, unsigned long *out, unsigned max)
{
    unsigned n = 0;
    if (!s) return 0;
    while (*s && n < max) {
        unsigned long v = 0;
        int digits = 0;
        while (*s == ' ' || *s == ',' || *s == ';') s++;
        while (*s >= '0' && *s <= '9') {
            if (v < 100000000UL) v = v * 10UL + (unsigned long)(*s - '0');
            s++; digits++;
        }
        if (!digits) break;
        out[n++] = v;
    }
    return n;
}

static int __attribute__((unused))
v2shot_wanted(const unsigned long *list, unsigned n, unsigned long swap)
{
    unsigned i;
    for (i = 0; i < n; i++) if (list[i] == swap) return 1;
    return 0;
}

/* bytes in one 24-bit BMP row, padded to 4 */
static unsigned long __attribute__((unused))
v2shot_row_bytes(unsigned long w) { return (w * 3UL + 3UL) & ~3UL; }

/* the 54-byte BITMAPFILEHEADER + BITMAPINFOHEADER of a w x h 24-bit
 * bottom-up BMP; returns the whole file's size */
static unsigned long __attribute__((unused))
v2shot_bmp_header(unsigned char *h, unsigned long w, unsigned long hgt)
{
    unsigned long img = v2shot_row_bytes(w) * hgt, file = 54UL + img;
    int i;
    for (i = 0; i < 54; i++) h[i] = 0;
#define V2S_PUT32(o, v) do { h[o] = (unsigned char)(v); h[(o)+1] = (unsigned char)((v) >> 8); \
                             h[(o)+2] = (unsigned char)((v) >> 16); h[(o)+3] = (unsigned char)((v) >> 24); } while (0)
    h[0] = 'B'; h[1] = 'M';
    V2S_PUT32(2, file);
    V2S_PUT32(10, 54UL);          /* pixel data offset */
    V2S_PUT32(14, 40UL);          /* BITMAPINFOHEADER size */
    V2S_PUT32(18, w);
    V2S_PUT32(22, hgt);           /* positive: bottom-up */
    h[26] = 1;                    /* planes */
    h[28] = 24;                   /* bits per pixel */
    V2S_PUT32(34, img);
    V2S_PUT32(38, 2835UL);        /* 72 dpi */
    V2S_PUT32(42, 2835UL);
#undef V2S_PUT32
    return file;
}

/* one row of RGB 565 to BGR 24, each channel widened by bit replication so
 * 0x1f -> 0xff and 0 -> 0 (white stays white); pads the row with zeros */
static void __attribute__((unused))
v2shot_565_row(const unsigned short *src, unsigned long w, unsigned char *dst)
{
    unsigned long x, pad = v2shot_row_bytes(w) - w * 3UL;
    for (x = 0; x < w; x++) {
        unsigned p = src[x];
        unsigned r = (p >> 11) & 0x1f, g = (p >> 5) & 0x3f, b = p & 0x1f;
        *dst++ = (unsigned char)((b << 3) | (b >> 2));
        *dst++ = (unsigned char)((g << 2) | (g >> 4));
        *dst++ = (unsigned char)((r << 3) | (r >> 2));
    }
    while (pad--) *dst++ = 0;
}

#if defined(_WIN32) || defined(__WIN32__)
#include <windows.h>
#include <stdlib.h>

/* Call at the start of grBufferSwap with the screen size. `read` reads the
 * back buffer top-down as RGB 565 into dst with the given stride (Glide's
 * grLfbReadRegion, passed in so this header needs no Glide types). */
typedef int (*v2shot_read_fn)(unsigned long w, unsigned long h, unsigned long stride, void *dst);

static void __attribute__((unused))
v2shot_on_swap(unsigned long w, unsigned long h, v2shot_read_fn read)
{
    static int armed = -1;
    static unsigned long list[V2SHOT_MAX_SWAPS], swaps;
    static unsigned nlist;
    static char prefix[MAX_PATH];
    unsigned short *px = NULL;
    unsigned char *row = NULL, hdr[54];
    char path[MAX_PATH + 32], buf[256];
    unsigned long n, y, file;
    HANDLE f;
    DWORD wr;
    int ok = 0;

    if (armed == 0) return;
    if (armed < 0) {
        armed = 0;
        if (GetEnvironmentVariableA("FX_V2_SHOT", prefix, sizeof prefix) && prefix[0] &&
            GetEnvironmentVariableA("FX_V2_SHOT_SWAPS", buf, sizeof buf)) {
            nlist = v2shot_parse_list(buf, list, V2SHOT_MAX_SWAPS);
            armed = nlist > 0;
        }
    }
    if (!armed) return;
    n = ++swaps;
    if (!v2shot_wanted(list, nlist, n) || !w || !h || w > 2048 || h > 2048) return;

    wsprintfA(path, "%s_%lu.bmp", prefix, n);
    px = (unsigned short *)malloc(w * h * 2UL);
    row = (unsigned char *)malloc(v2shot_row_bytes(w));
    if (px && row && read(w, h, w * 2UL, px)) {
        f = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (f != INVALID_HANDLE_VALUE) {
            file = v2shot_bmp_header(hdr, w, h);
            ok = WriteFile(f, hdr, 54, &wr, NULL) && wr == 54;
            for (y = h; ok && y-- > 0; ) {          /* BMP rows go bottom-up */
                v2shot_565_row(px + y * w, w, row);
                ok = WriteFile(f, row, v2shot_row_bytes(w), &wr, NULL) && wr == v2shot_row_bytes(w);
            }
            CloseHandle(f);
            (void)file;
        }
    }
    free(px);
    free(row);
    V2TRACE("FX_V2_SHOT swap %lu %lux%lu -> %s: %s (pre-filter, pre-gamma frame buffer)",
            n, w, h, path, ok ? "written" : "FAILED");
}
#endif /* _WIN32 */
#endif /* V2SHOT_H */
