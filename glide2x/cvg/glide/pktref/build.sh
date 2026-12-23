#!/bin/sh
# build.sh [native|win32|all|check] [outdir] - build fork_pktref from this fork's
# own Glide 2 sources (gglide.c, gxdraw.c, gdraw.c: unmodified). See README.md.
#   native  fork_pktref      host gcc, x86-64, the fork's files at the DLL's -O2 -ffast-math
#           fork_pktref_seq  the same with RGBA_COMP sequenced: each packed colour
#                            component from its own sum (see seqhdr below)
#   win32   fork_pktref.exe  i686-w64-mingw32-gcc with the DLL's own flags (x87,
#           -O2 -ffast-math -march=pentium): the DLL's arithmetic; run it under Wine
#   check   native, then every examples/*.txt against examples/*.out (fork_pktref)
#           and examples/*.seq.out (fork_pktref_seq); exit 1 on any difference
# The colour form is the one define in DEFS below, written once so that a tool can
# set it (retro-agent voodoo2/tools/pktref_build.sh). As shipped it is 0, the
# configuration Makefile.mingw builds: R, G, B and A each a float word, no packed-
# colour bit; RGBA_COMP is then not even defined, so fork_pktref_seq computes what
# fork_pktref does. Set to 1 it builds the packed form of fork 9b594e6 and earlier
# (one ARGB word), and check compares examples/*.packed.out and *.packed.seq.out.
# The three files are compiled from copies, beside an fxinline.h written for that
# compiler by the fork's own fxgasm_cross.sh. The tree's fxinline.h is gitignored
# and exists only after a DLL build; it is never read here.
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
DEFS="-DGLIDE_HW_TRI_SETUP=1 -DGLIDE_PACKED_RGB=0 -DGLIDE_TRI_CULLING=1 -DGLIDE_DEFAULT_GAMMA=1.3f
 -DGLIDE_LIB=1 -DGLIDE_BLIT_CLEAR=1 -DGLIDE_CHIP_BROADCAST=1 -DCVG -DGLIDE_USE_C_TRISETUP=1
 -DUSE_PACKET_FIFO=1 -DGLIDE_PACKET3_TRI_SETUP=1 -DGLIDE_SPLASH -DNDEBUG"
INC="-I$SRC -I$CVG/incsrc -I$CVG/init -I$SW/fxmisc -I$SW/newpci/pcilib -I$SW/fxmemmap"
# which recorded outputs check compares: the colour form the define above builds
case $DEFS in *PACKED_RGB=1*) FORM=packed EXT=packed. ;; *) FORM=unpacked EXT= ;; esac

stage() { # <dir> <cc> <flags...> - copies of the three files, and fxinline.h for <cc>
  d=$1 cc=$2; shift 2
  rm -rf "$d"; mkdir -p "$d"
  cp "$SRC/gglide.c" "$SRC/gxdraw.c" "$SRC/gdraw.c" "$SRC/fxgasm.c" "$SRC/fxgasm_cross.sh" "$d/"
  (cd "$d" && sh ./fxgasm_cross.sh "$cc" "$* $DEFS $INC")
  rm -f "$d/fxgasm.c" "$d/fxgasm_cross.sh" "$d/fxgasm.h"
  grep -q '^#define kInternalFogTableEntryCount 0x' "$d/fxinline.h" ||
    { echo "build.sh: fxgasm_cross.sh wrote no kInternalFogTableEntryCount" >&2; exit 1; }
}

build() { # <cc> <out> <stage dir> <optimisation of the fork's files> <flags for all...>
  cc=$1 out=$2 d=$3 opt=$4; shift 4
  objs=""
  for f in "$HERE/fork_pktref.c" "$d/gglide.c" "$d/gxdraw.c" "$d/gdraw.c"; do
    o="$d/$(basename "$f" .c).o"
    # the fork's files as the DLL compiles them, warnings and all; ours with -Wall
    case $f in */fork_pktref.c) w="-O2 -Wall";; *) w="$opt -w";; esac
    $cc "$@" $w $DEFS $INC -c -o "$o" "$f"
    objs="$objs $o"
  done
  $cc "$@" -o "$out" $objs
  rm -rf "$d"
  echo "built $out ($(md5sum < "$out" | cut -c1-32), $(stat -c %s "$out") B)"
}

# fork_pktref_seq: RGBA_COMP's three components sequenced. As fxglide.h writes
# it, B | G | R each assign _GlideRoot.pool.ftemp1 and read it back unsequenced
# (C11 6.5p2); gcc's front end hoists the three assignments ahead of the three
# reads at every -O, so G and B come out of R's sum - in the DLL's own
# grDrawPolygonVertexList and C trisetup as here (README.md). This build puts
# a copy of fxglide.h beside the staged copies, with that one macro redefined:
# the same arithmetic per component.
seqhdr() { # <stage dir>
  S=$1
  cp "$SRC/fxglide.h" "$S/"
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
  stage "$OUT/stage-native" gcc $H
  build gcc "$OUT/fork_pktref" "$OUT/stage-native" "-O2 -ffast-math" $H
  stage "$OUT/stage-seq" gcc $H
  seqhdr "$OUT/stage-seq"
  build gcc "$OUT/fork_pktref_seq" "$OUT/stage-seq" "-O2 -ffast-math" $H ;;
esac
case $WHAT in win32|all)
  W="-m32 -march=pentium -mtune=pentium -D__USE_MINGW_ANSI_STDIO=0 -D__WIN32__ -DDIRECTX
 -D__3Dfx_PCI_CFG__ -UWINNT"
  stage "$OUT/stage-win32" i686-w64-mingw32-gcc $W
  build i686-w64-mingw32-gcc "$OUT/fork_pktref.exe" "$OUT/stage-win32" "-O2 -ffast-math" $W \
    -static-libgcc -s ;;
esac
case $WHAT in check)
  ok=0 bad=0
  echo "colour: $FORM (examples/*.${EXT}out, examples/*.${EXT}seq.out)"
  for t in "$HERE"/examples/*.txt; do
    for v in fork_pktref:${EXT}out fork_pktref_seq:${EXT}seq.out; do
      exp="${t%.txt}.${v#*:}"
      if "$OUT/${v%%:*}" < "$t" | cmp -s - "$exp"; then ok=$((ok + 1))
      else bad=$((bad + 1)); echo "DIFFERS: ${v%%:*} < $(basename "$t") vs $(basename "$exp")"; fi
    done
  done
  echo "check: $ok match, $bad differ"
  [ "$bad" -eq 0 ] ;;
esac
