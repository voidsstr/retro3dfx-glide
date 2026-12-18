# glide3x/h5/glide3/splash/Makefile - 3dfxspl3.dll, the voodoo-cleanroom
# splash plugin our h5 glide3x loads (gsst.c doSplash). Clean-room lane.
# See vcrsplash.c (the interface) and vcrsplash_art.h (what is drawn).
#
#   make -C glide3x/h5/glide3/splash [CROSS=i686-w64-mingw32-]
#
# No C runtime (-nostdlib, our own DllMainCRTStartup): imports kernel32 only.
# Reproducible: no PE timestamp, so the same source gives the same md5.
# Exports carry 3dfx's decorated names (_fxSplashInit@24 ...), which is what
# gsst.c asks GetProcAddress for, plus the plain names.
# Pentium III floor (.124-class CPUs have SSE1 and no SSE2): x87 maths and no
# SSE or MMX at all - the splash is ~1000 vertices a frame, nothing to gain.
CROSS  ?= i686-w64-mingw32-
CC      = $(CROSS)gcc
OBJDUMP = $(CROSS)objdump
CFLAGS  = -m32 -O2 -march=pentium3 -mtune=pentium4 -mfpmath=387 -mno-sse -mno-mmx -Wall -Wextra \
          -Wno-unused-function -fno-strict-aliasing -ffreestanding \
          -fno-stack-protector -fno-asynchronous-unwind-tables
LDFLAGS = -shared -m32 -s -nostdlib -Wl,--no-undefined -Wl,--enable-stdcall-fixup \
          -Wl,-e,_DllMainCRTStartup@12 -Wl,--disable-auto-image-base -Wl,--image-base,0x6c800000 \
          -Wl,--no-insert-timestamp

all: 3dfxspl3.dll

3dfxspl3.def: Makefile
	@printf '%s\n' 'LIBRARY "3dfxspl3.dll"' 'EXPORTS' \
	  '    _fxSplashInit@24 = fxSplashInit@24' '    fxSplashInit@24' \
	  '    _fxSplashShutdown@0 = fxSplashShutdown@0' '    fxSplashShutdown@0' \
	  '    _fxSplash@20 = fxSplash@20' '    fxSplash@20' \
	  '    _fxSplashPlug@16 = fxSplashPlug@16' '    fxSplashPlug@16' > $@

vcrsplash.o: vcrsplash.c vcrsplash_art.h Makefile
	$(CC) $(CFLAGS) -c -o $@ vcrsplash.c

3dfxspl3.dll: vcrsplash.o 3dfxspl3.def
	$(CC) $(LDFLAGS) -o $@ 3dfxspl3.def vcrsplash.o -lkernel32 -lgcc
	@$(OBJDUMP) -p $@ | sed -n '/\[Ordinal\/Name Pointer\] Table/,/^$$/p' | grep '\] '

clean:
	rm -f vcrsplash.o 3dfxspl3.dll 3dfxspl3.def
