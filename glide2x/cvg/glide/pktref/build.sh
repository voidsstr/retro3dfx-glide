#!/bin/sh
# build.sh [native|win32|all|check] [outdir] - build fork_pktref from this fork's
# own Glide 2 sources (gglide.c, gxdraw.c, gdraw.c: unmodified). See README.md.
#   check   native, then every examples/*.txt against examples/*.out (fork_pktref)
#           and examples/*.seq.out (fork_pktref_seq); exit 1 on any difference
#   native  fork_pktref      host gcc, x86-64, the fork's files at the DLL's -O2 -ffast-math
#           fork_pktref_seq  the same at -O0: each packed colour component from its own sum
#   win32   fork_pktref.exe  i686-w64-mingw32-gcc with the DLL's own flags (x87,
#           -O2 -ffast-math -march=pentium): the DLL's arithmetic; run it under Wine
# Both host builds are non-PIE: FARRAY() casts vertex pointers to int, so the
# vertices (static) must sit below 2 GB.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
SRC=$HERE/../src
CVG=$HERE/../..
SW=$CVG/../../swlibs
WHAT=${1:-native}
OUT=${2:-$HERE/out}
mkdir -p "$OUT"
# the C-trisetup variant's defines (Makefile.mingw without USE_X86), less FX_DLL_ENABLE
DEFS="-DGLIDE_HW_TRI_SETUP=1 -DGLIDE_PACKED_RGB=1 -DGLIDE_TRI_CULLING=1 -DGLIDE_DEFAULT_GAMMA=1.3f
 -DGLIDE_LIB=1 -DGLIDE_BLIT_CLEAR=1 -DGLIDE_CHIP_BROADCAST=1 -DCVG -DGLIDE_USE_C_TRISETUP=1
 -DUSE_PACKET_FIFO=1 -DGLIDE_PACKET3_TRI_SETUP=1 -DGLIDE_SPLASH -DNDEBUG"
INC="-I$SRC -I$CVG/incsrc -I$CVG/init -I$SW/fxmisc -I$SW/newpci/pcilib -I$SW/fxmemmap"

build() { # <cc> <out> <optimisation of the fork's files> <flags for all...>
  cc=$1 out=$2 opt=$3; shift 3
  objs=""
  for f in "$HERE/fork_pktref.c" "$SRC/gglide.c" "$SRC/gxdraw.c" "$SRC/gdraw.c"; do
    o="$OUT/$(basename "$out" .exe)-$(basename "$f" .c).o"
    # the fork's files as the DLL compiles them, warnings and all; ours with -Wall
    case $f in */fork_pktref.c) w="-O2 -Wall";; *) w="$opt -w";; esac
    $cc "$@" $w $DEFS $INC -c -o "$o" "$f"
    objs="$objs $o"
  done
  $cc "$@" -o "$out" $objs
  rm -f $objs
  echo "built $out ($(md5sum < "$out" | cut -c1-32), $(stat -c %s "$out") B)"
}

# fork_pktref_seq: RGBA_COMP's three components sequenced. As fxglide.h writes
# it, B | G | R each assign _GlideRoot.pool.ftemp1 and read it back unsequenced
# (C11 6.5p2); gcc's front end hoists the three assignments ahead of the three
# reads at every -O, so G and B come out of R's sum - in the DLL's own
# grDrawPolygonVertexList and C trisetup as here (README.md). This build
# compiles copies of the three files beside a copy of fxglide.h with that one
# macro redefined, the same arithmetic per component.
seqsrc() {
  S=$OUT/seqsrc; rm -rf "$S"; mkdir -p "$S"
  cp "$SRC/gglide.c" "$SRC/gxdraw.c" "$SRC/gdraw.c" "$SRC/fxglide.h" "$S/"
  cat >> "$S/fxglide.h" <<'EOS'

/* [fork_pktref seq] each component on its own, in order */
#undef RGBA_COMP
#define RGBA_COMP(__fpVal, __fpBias, __fpShift, __fpMask) \
({ union { float f; FxU32 u; } __pc; \
   __pc.f = (float)((float)(__fpVal) + (float)(__fpBias)); \
   _GlideRoot.pool.ftemp1 = __pc.f; \
   ((((float)(__fpVal)) > 255.0f) \
    ? (__fpMask) \
    : ((((float)(__fpVal)) < 0.0f) \
       ? 0x00UL \
       : (__pc.u & (__fpMask)))) << (__fpShift); })
EOS
}

case $WHAT in native|all|check)
  # sections + --gc-sections: the host link then needs none of what gglide.c's
  # other entry points call (fork_pktref.c's stubs are for the PE link)
  H="-fpermissive -fno-pie -no-pie -ffunction-sections -fdata-sections -Wl,--gc-sections"
  build gcc "$OUT/fork_pktref" "-O2 -ffast-math" $H
  seqsrc
  SRC0=$SRC; SRC=$OUT/seqsrc
  build gcc "$OUT/fork_pktref_seq" "-O2 -ffast-math" $H
  SRC=$SRC0; rm -rf "$OUT/seqsrc" ;;
esac
case $WHAT in win32|all)
  build i686-w64-mingw32-gcc "$OUT/fork_pktref.exe" "-O2 -ffast-math" -m32 -march=pentium \
    -mtune=pentium -D__USE_MINGW_ANSI_STDIO=0 -D__WIN32__ -DDIRECTX -D__3Dfx_PCI_CFG__ -UWINNT \
    -static-libgcc -s ;;
esac
case $WHAT in check)
  ok=0 bad=0
  for t in "$HERE"/examples/*.txt; do
    for v in fork_pktref:out fork_pktref_seq:seq.out; do
      exp="${t%.txt}.${v#*:}"
      if "$OUT/${v%%:*}" < "$t" | cmp -s - "$exp"; then ok=$((ok + 1))
      else bad=$((bad + 1)); echo "DIFFERS: ${v%%:*} < $(basename "$t") vs $(basename "$exp")"; fi
    done
  done
  echo "check: $ok match, $bad differ"
  [ "$bad" -eq 0 ] ;;
esac
