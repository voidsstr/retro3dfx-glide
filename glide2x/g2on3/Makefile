# glide2x/g2on3/Makefile - glide2x.dll for the Voodoo 4/5: the Glide 2 API over
# our h5 glide3x.dll. Clean-room lane (voodoo-cleanroom). See g2on3.c.
#
#   make -C glide2x/g2on3 [CROSS=i686-w64-mingw32-]
#
# Output: glide2x.dll (+ glide2x.def). It links only kernel32/user32/msvcrt;
# glide3x.dll is loaded at run time (g2on3.c g3_open). Every export carries
# four names - grX@N, _grX@N, grX, _grX - like our glide3x after
# build-stack.sh's dual_abi_relink, because Glide 2 games are MSVC-built and
# import _grX@N.
#
# Flags: Pentium III floor (.124-class CPUs have SSE1 and no SSE2), tuned for
# the P4 like the ICD. The translator does almost no arithmetic; the flags
# only have to be safe.
CROSS  ?= i686-w64-mingw32-
CC      = $(CROSS)gcc
OBJDUMP = $(CROSS)objdump
G2SRC   = ../h3/glide/src
CFLAGS  = -m32 -O2 -march=pentium3 -mtune=pentium4 -Wall -Wextra -Wno-unused-parameter \
          -Wno-unused-function -fno-strict-aliasing \
          -DFX_DLL_ENABLE -I. -I$(G2SRC) -I../h3/incsrc -I../../swlibs/fxmisc
LDFLAGS = -shared -m32 -s -static-libgcc -Wl,--no-undefined -Wl,--enable-stdcall-fixup

all: glide2x.dll

glide2x.def: g2exports.h Makefile
	@echo "LIBRARY glide2x.dll" > $@
	@echo "EXPORTS" >> $@
	@sed -n 's/^G2X(\([A-Za-z0-9_]*\), *\([0-9]*\)).*/    \1@\2\n    _\1@\2 = \1@\2\n    \1 = \1@\2\n    _\1 = \1@\2/p' g2exports.h >> $@

g2on3.o: g2on3.c g2on3.h Makefile
	$(CC) $(CFLAGS) -c -o $@ g2on3.c

glide2x.dll: g2on3.o glide2x.def
	$(CC) $(LDFLAGS) -o $@ glide2x.def g2on3.o -luser32 -lkernel32
	@n=$$($(OBJDUMP) -p $@ | sed -n '/\[Ordinal\/Name Pointer\] Table/,/^$$/p' | grep -c '\] '); \
	  echo "  glide2x.dll: $$n exported names"

clean:
	rm -f g2on3.o glide2x.dll glide2x.def

.PHONY: all clean
