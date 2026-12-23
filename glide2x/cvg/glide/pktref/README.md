# fork_pktref - the packet words this Glide 2 writes, computed off the card

A packet oracle for the Voodoo 2 (cvg) Glide 2 in this fork. It links the fork's
own `gglide.c`, `gxdraw.c` and `gdraw.c` **unmodified** and points the command FIFO
at memory, then prints every FIFO dword Glide writes for `grDrawTriangle` and
`grDrawPolygonVertexList`. Nothing here touches hardware: no window is opened,
`_FifoMakeRoom` is replaced by one that records where Glide asked for room and
grants it, and the gc is gpci.c's zeroed boot gc with the constant pool set
as `_GlideInitEnvironment` sets it.

It also holds Glide to `fxV2XGetTransport`'s promise (gsst.c). Around every state
change it compares the three fields the transport points at (`paramMask`,
`cullStripHdr`, the vertex size) and the state serial. Each `layout` line says how
often the serial moved, and the oracle exits 3 if a field changed and the serial
did not. Three routes reach those fields, and each has a directive: `state`
(`_grRebuildDataList`), `cull` (`grCullMode`) and `setstate` (`grGlideSetState`,
which recomputes the parameter set in `_grUpdateParamIndex`, the function
`grHints(GR_HINT_STWHINT)` and `_grValidateState` call too).

The colour form is the one the DLL ships (`GLIDE_PACKED_RGB=0`, Makefile.mingw
since 3184842): R, G, B and A are each a float word. `GLIDE_PACKED_RGB=1` (one ARGB
word, the form of 9b594e6 and earlier) still builds, for comparison.

Made for mglx (retro-agent `voodoo-cleanroom/minigl`), whose own packet emitters
must write what Glide writes. Clean-room agents run it as a black box: the input
and output formats below are its whole interface. Same licence as the Glide
source in this tree (`glide2x/glide_license.txt`).

## Build and check

    sh glide2x/cvg/glide/pktref/build.sh [native|win32|all|check] [outdir]   # outdir: pktref/out

| binary | what it is |
|---|---|
| `fork_pktref` | host gcc, x86-64, the fork's files at the DLL's own `-O2 -ffast-math`. What the shipped code computes. |
| `fork_pktref_seq` | the same, with a copy of `fxglide.h` beside the copied files whose `RGBA_COMP` is redefined to sequence its three components. In the shipped form nothing uses `RGBA_COMP`, so its output is `fork_pktref`'s, byte for byte; in the packed form it shows what the packing should give (see the end). |
| `fork_pktref.exe` | `i686-w64-mingw32-gcc` with the DLL's flags (`-O2 -ffast-math -march=pentium`, x87): the DLL's own arithmetic. Console program; run it under Wine. |

`build.sh check` builds the two host binaries and compares their output for every
`examples/*.txt` with `examples/*.out` (`fork_pktref`) and `examples/*.seq.out`
(`fork_pktref_seq`); it exits 1 on any difference. The colour form is the one
`-DGLIDE_PACKED_RGB=` in `DEFS` (build.sh names it once, so a tool can switch it;
retro-agent's `voodoo2/tools/pktref_build.sh` does). Set to 1, `check` compares
`examples/*.packed.out` and `examples/*.packed.seq.out` instead.

The fork's three files are compiled from copies under the output folder. Beside
them is an `fxinline.h` that the fork's own `src/fxgasm_cross.sh` writes for that
build's compiler. The tree's `fxinline.h` is gitignored and exists only after a
DLL build, so a fresh clone builds the oracle too; it is never read here. Nothing
is written into the tree. Paths must not contain spaces. Both host builds are
linked non-PIE: `FARRAY()` casts a vertex pointer to `int`, so the vertices
(static arrays) must sit below 2 GB. The binaries' md5 depends on the output
folder (`__FILE__` paths are compiled in); their output does not.

## Input (stdin)

One directive per line; `#` starts a comment; blank lines are ignored. A number is
decimal or `0x` hex. A float is decimal (`strtod`), or `@XXXXXXXX`: exactly these
IEEE single bits.

| directive | meaning |
|---|---|
| `state paramIndex=<P> [cull=<C>]` | Sets `gc->state.paramIndex` and `gc->state.cull_mode`, then calls Glide's own `_grRebuildDataList()`. That rebuilds the data list, `paramMask`, the vertex size, `cullStripHdr` and `triPacketHdr`. Prints a `layout` line. Required before the first draw. |
| `cull <C>` | Calls the public `grCullMode(<C>)`: it sets the mode and rewrites only the two headers (`_grUpdateTriPacketHdr`), keeping the parameter list. Prints a `layout` line. Needs a `state` or `setstate` line first. |
| `setstate [key=<n> ...]` | Calls the public `grGlideSetState` with a copy of the gc's state, the fields named changed. Glide writes the state registers (printed as `word` lines, then a `setstate` line) and recomputes the paramIndex from the state in `_grUpdateParamIndex`, which rebuilds the list and the headers. Prints a `layout` line. The keys: `fbzColorPath`, `fbzMode`, `fogMode` (the register values), `tmuMask` (0 to 7), `hints` (`paramHints`, `GR_STWHINT_*` bits), `itrgb`, `delta0`, `italpha` (0 or 1: `cc_requires_it_rgb`, `cc_delta0mode`, `ac_requires_it_alpha`), `cull=<C>`. Can stand for the first `state` line. |
| `room <bytes>` | Sets the FIFO room Glide sees now (`fifoRoom`). The default is 1048576, so nothing splits. |
| `refill <bytes>` | The room `_FifoMakeRoom` leaves (at least what Glide asked for). The default is 1048576. |
| `v <x> <y> [field=<float> ...]` | Appends a `GrVertex`. Fields not given are 0. |
| `tri` | `grDrawTriangle(v0, v1, v2)` over the pending vertices. There must be exactly three. The list is then cleared. |
| `poly` | `grDrawPolygonVertexList(n, list)` over the pending vertices (0 to 32768 of them). The list is then cleared. |

How the directive values are written:

- `<P>` (paramIndex) is a number (0 to 0xff), or `STATE_REQUIRES_*` names joined by `|`, one name per bit 0 to 7: `rgb` (0x01), `a` (0x02), `ooz` (0x04), `oow` (0x08, W to the FBI), `w0` (0x10), `st0` (0x20), `w1` (0x40), `st1` (0x80).
- `<C>` (cull) is `disable` (0, the default), `negative` (1) or `positive` (2): `GR_CULL_*`.
- The vertex fields are named as in `GrVertex`: `z r g b ooz a oow s0 t0 w0 s1 t1 w1`. Here `sN`, `tN` and `wN` are `tmuvtx[N].sow`, `.tow` and `.oow`.

Exit status: 0 when everything ran. 2 on bad input, with `fork_pktref: line N: ...` on stderr. 3 when a `state`, `cull` or `setstate` line changed `paramMask`, `cullStripHdr` or the vertex size and the state serial did not move (`fork_pktref: line N: !!! ...` on stderr). Output up to that line has already been printed.

## Output (stdout)

    layout paramIndex=0x0f cull=0 paramMask=0x00003c00 cullStripHdr=0x02003c03 triPacketHdr=0x02003cc3 vertexBytes=32 triBytes=96 dataList=3,4,5,7,6,8 serial=+2
    draw 1 tri 3
    word 0x02003cc3
    word 0x41200000
    word 0x41200000
    word 0x437f0000
    word 0x43000000
    word 0x00000000
    word 0x437f0000
    ...
    done 1 words=25 room=1048476

That is the start of `examples/colour.out`: x and y (10, 10), then R, G, B and A
(255, 128, 0, 255) as four float words, then 1/z and 1/w. In `examples/split.out`
the room runs out in the middle of a fan, and Glide asks for more before the next
packet:

    word 0x40400000
    makeroom 76
    word 0x024014d3
    ...
    done 2 words=32 room=4020

| line | meaning |
|---|---|
| `layout ...` | Glide's state after the `state` or `cull` line. `paramMask` is header bits 21:10; bit 28 (packed colour) only in the packed form. `cullStripHdr` is `sMode << 22 \| paramMask \| 3`. `triPacketHdr` is the independent-triangle header. `vertexBytes` and `triBytes` are `_GlideRoot.curVertexSize` and `curTriSize`. `dataList` is the parameter list `gc->tsuDataList` as `GrVertex` float indices (3 r, 4 g, 5 b, 7 a, 6 ooz, 8 oow, 9 s0, 10 t0, 11 w0, 12 s1, 13 t1, 14 w1), or `-` when empty. In the packed form there is no 4 or 5: the 3 entry stands for the packed word and a following 7 is folded into it. `serial=+N`: how many times that line's call moved `fxV2XGetTransport`'s state serial (+2 for a `state` line: `_grRebuildDataList`, then `_grUpdateTriPacketHdr`; +1 for a `cull` line; +3 for a `setstate` line: `_grUpdateParamIndex` first, then the two, even when nothing changed). |
| `setstate words=<w> room=<r>` | `grGlideSetState` wrote the `w` words above it: the state registers, and a NOP before them when texture mapping turned on or off. |
| `draw <i> tri\|poly <n>` | Draw `i` begins, with `n` vertices. |
| `word 0xXXXXXXXX` | One FIFO dword, in the order Glide wrote it. |
| `makeroom <bytes>` | Glide called `_FifoMakeRoom(bytes)` at this point, after the words above it. On the card this is where it would wait or wrap. The wrap's jump packet is not modelled. |
| `done <i> words=<w> room=<r>` | Draw `i` wrote `w` words (`words=0` for a culled triangle). `room` is the FIFO room left. |

## What it covers

- **The layout.** `_grRebuildDataList` and `_grUpdateTriPacketHdr` for paramIndex bits 0 to 7 and the three cull modes: the parameter order (R, G, B, A, 1/z, 1/w, then W, S, T for each TMU), the vertex size, and both headers. With culling on, the triangle header loses the cull-enable bit (Glide culls those in software) and keeps the sign. The strip/fan header keeps both. In the packed form: the packed-colour rule (RGB or ARGB only, alpha alone goes as a float).
- **`grCullMode`** (the `cull` line): its headers are the ones a full rebuild with that mode gives (`examples/serial.txt`).
- **`grGlideSetState` and `_grUpdateParamIndex`** (the `setstate` line, `examples/setstate.txt`): the paramIndex worked out from iterated RGB and alpha, the depth mode (z or w buffer), fog, texture mapping with `tmuMask`, and the STWHINT hints, which is also the whole of what `grHints(GR_HINT_STWHINT)` does after its "did the hints change" test. Its serial bump is the first of the three, and only the recorded `serial=+3` shows it: `_grRebuildDataList`'s and `_grUpdateTriPacketHdr`'s bumps follow it, so a field never changes with the serial standing still and the exit-3 check cannot see it go.
- **The state serial `fxV2XGetTransport` hands out**: every line that rebuilds the layout or the headers moves it, and a field that changes without it stops the oracle (exit 3).
- **`grDrawTriangle`, through the C triangle setup `_trisetup_nogradients`** (`GLIDE_USE_C_TRISETUP`). Zero-area and back-face culling happen in software, through the float area sign. Then one BDDBDD packet: x, y, the parameters (in the packed form: x, y, the packed colour, the rest).
- **`grDrawPolygonVertexList`.** A fan: BDDDDD, then DDDDDD continuation packets of at most 15 vertices. The split also follows the FIFO room (`FIFO_VERT`), and `_FifoMakeRoom` is called where Glide calls it.
- **The FIFO room bookkeeping**: `room`, `refill`, and the `makeroom` points.

## What it does not cover

- **The triangle setup a shipped `glide2x_v2.dll` uses.** That is the asm one in xdraw2 (the generic walk, and since e2706dd `_trisetup[_cull]_urgb`/`_uargb` for RGB and ARGB, which send R, G, B and A straight from the vertex in the data list's order), never run here; this is the C path of `glide2x_v2_c.dll`. The two agree only as far as someone has checked.
- **`grHints` itself and `_grValidateState`.** Both live outside the three linked files (diglide.c, gsst.c) and reach the layout only through `_grUpdateParamIndex`, which `setstate` runs. `grHints(GR_HINT_STWHINT)` calls it only when the hints changed.
- **The state calls that set the fields `setstate` takes** (grColorCombine, grAlphaCombine, grDepthBufferMode, grFogMode, grTexCombine and the rest): `setstate` sets the fields themselves.
- **V2TC vertex continuation** (`GLIDE_TRI_CONT`, the tc/tcn/tcs builds).
- **The other draw calls**: `grDrawPolygon` (indexed), the planar polygons, points, lines and the AA calls.
- **Real FIFO behaviour**: the wrap and its jump packet, and holes.
- **Every other state change.** Give the fields to `setstate`, or the paramIndex to `state`.

## The shipped form has no packed colour

In the form Makefile.mingw builds (`GLIDE_PACKED_RGB=0`), `RGBA_COMP` does not exist.

- `fxglide.h` defines `RGBA_COMP`, `RGBA_COMP_CLAMP`, the `kPackBias*`/`kPackShift*`/`kPackMask*` names and the pool's `fBiasHi`/`fBiasLo` only under `#if GLIDE_PACKED_RGB`.
- Every use of it in this tree (gaa.c 31, gdraw.c 28, gxdraw.c 8 lines) sits inside an `#if GLIDE_PACKED_RGB` block, and the DLL links without it.
- `fork_pktref_seq` redefines it and gives `fork_pktref`'s output, byte for byte, for every example: `colour`, `params` and `split` among them send colour.

So the colour words are the application's floats, unchanged: (255, 128, 0, 255) is sent as 0x437f0000, 0x43000000, 0x00000000, 0x437f0000. The section below is about the packed form, which every build before 3184842 sent (9b594e6's was Quake II's `glide2x.dll` on `.243` as 79b8644c until 2026-12-22).

## Packed colour (`GLIDE_PACKED_RGB=1`): what that code computed

`RGBA_COMP` (fxglide.h) packs a component in two steps. It stores `v + bias` to `_GlideRoot.pool.ftemp1`, then reads those bits back. `grDrawPolygonVertexList`, `grDrawPolygon`, `grDrawPoint`, `grDrawLine` and the C triangle setup all OR three of these together: `B | G | R`. The three assignments to `ftemp1` are unsequenced (C11 6.5p2). gcc's front end hoists all three ahead of the three reads, at every optimisation level (`-O0` too). So every read sees R's sum:

- **G** becomes R's integer part.
- **B** becomes the low byte of R's sum, which is 256 times R's fraction (0 for a whole number).
- **A** is a separate statement and comes out right.

Each component's clamp still tests its own value: above 255 gives 0xff, below 0 gives 0. An in-range (255, 128, 0, 255) is sent as 0xffffff00 instead of 0xffff8000.

**This was in the DLLs of that form, not only in this oracle.** In our build of commit 9b594e6 (`glide2x_v2.dll`, md5 9daee66a985127f7a085bb512a9f6ac1), the code is the same as the deployed 79b8644c; only the image base differs. Its `grDrawPolygonVertexList@8` does this:

1. At +0x1d6, +0x1e7 and +0x1f4 it stores B's, G's and R's sums to `ftemp1` (0x70ff80d4).
2. At +0x1f0 it keeps R's sum in `0x30(%esp)`.
3. It then builds B from that slot (`and $0xff`, +0x217), G from it (`and $0xff00`), and R from it (`shl $8; and $0xff0000`).

`grDrawPoint@4` does the same: stores at 0x70fc5dc1, 0x70fc5dd2 and 0x70fc5ddf, then `and $0xff` on R's saved sum. The C trisetup in `glide2x_v2_c.dll` does too (three stores at `_trisetup_nogradients@12`+0x177, +0x188 and +0x197). `fork_pktref` built packed reproduces this (`examples/*.packed.out`), and so did `fork_pktref.exe` under Wine (the DLL's compiler and flags). `fork_pktref_seq` gives each component its own sum (`examples/*.packed.seq.out`): (255, 128, 0, 255) becomes 0xffff8000. That is A<<24 \| R<<16 \| G<<8 \| B, as the packet format defines the packed colour.

The rounding is Glide's own, in both builds:

- **R, G and A** take the integer part after rounding to 1/256, because their bias is 2^15.
- **B** rounds to nearest-even, because its bias is 2^23.

So (0.5, 1.5, 2.5) packs to 0x00000102.

## Arithmetic

The host build computes in SSE single precision; the DLL computes in x87 with the game's FPU control word. For finite inputs, words that are copies (x, y and the parameters) and the packed colour do not depend on that. The software cull test of a triangle whose signed area is within rounding of zero can. `fork_pktref.exe` under Wine runs with Wine's default control word.

Verified on 2026-12-22, packed form (9b594e6 + the transport). The four `examples/*.txt` gave byte-identical output from `fork_pktref` and from `fork_pktref.exe`, run under Wine in docker image `retro-wine-gl:bookworm` (247 FIFO words). `build.sh check` passed in a `git archive` export with no `fxinline.h`, and failed in one when the fan limit in gdraw.c was broken (`FIFO_MAX_VERT` 15 to 14: `split` differs, exit 1) or when `RGBA_COMP` was sequenced in `fxglide.h` (`colour`, `params` and `split` differ).

Verified on 2026-12-23, on the merge of the transport onto e2706dd (unpacked):

- The five `examples/*.txt` give byte-identical output from `fork_pktref` and from `fork_pktref.exe` under Wine (same image): 371 FIFO words.
- `build.sh check` passes in both forms (10 match each).
- The packed outputs of the four older examples are the 2026-12-22 ones with ` serial=+2` added to each `layout` line and nothing else changed.
- Unpacked against packed, the same inputs: `colour` 50 words against 32, `params` 86 against 80, `split` 155 against 105, `cull` 30 against 30 (no colour). In `split`, 52 bytes of room take two 24-byte vertices before Glide asks for more, where they took three 16-byte ones.

Verified on 2026-12-23, `setstate` (this commit; gglide.c, gxdraw.c and gdraw.c unchanged):

- `build.sh check` passes in both forms: 12 match each. The ten older recordings are unchanged.
- `examples/setstate.txt`: six `setstate` lines, each `serial=+3`, the same state twice included; one `cull` line `+1`. The paramIndex goes 0x05 (RGB, 1/z), 0x0b (RGB, A, 1/w), 0x2b (+ S0 T0), 0x3b (+ W0 with `hints=2`).
- With `_grUpdateParamIndex`'s bump deleted from a copy of gglide.c, `check` fails on `setstate` only (`10 match, 2 differ`); no other recording sees that line.
