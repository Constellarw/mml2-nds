# MML2-NDS Port Notes (Milestone 1)

## Architecture & Memory Budget (DS Mode, 4 MB Main RAM)
- **Memory Model:** Native C globals + `g_fileMemory` (976 KiB, `FILE_MEMORY_SIZE = 0xF4000`). No 2 MB `ps1ram` arena.
- **Resident `arm9.elf` (`SLUS_011.40` + `COMMON/GAME.BIN` + shared data + NDS runtime):**
  - `.text`: `447,296 B` (436.8 KiB)
  - `.rodata`: `25,020 B` (24.4 KiB)
  - `.data`: `299,912 B` (292.9 KiB)
  - `.bss`: `1,325,068 B` (1,294.0 KiB, includes 976 KiB `g_fileMemory`)
  - `.itcm`: `5,164 B` (5.0 KiB)
  - `__end__`: `0x02204C4C` (2,067.1 KiB static RAM)
  - `__eheap_end`: `0x02380000`
  - **Free heap at boot:** `1,553,332 B` (**1,516.9 KiB / 1.48 MiB**)
- **Dynamic Overlays (95 `.dsl` + `.fix`):**
  - Generated deterministically by `tools/gen_overlays.py` from `arm-none-eabi-nm` symbol graph.
  - 93 stage overlays (`st00`..`st5c`), 1 special-weapon overlay (`pl00r`), 1 sub-screen overlay (`subscn`).
  - Linked with `-Wl,--gc-sections -Wl,-u,mml2_ovl_desc` against shared archives (`libstage_all.a`, `libpl00r_all.a`, `libsubscn_all.a`).
  - 16-byte ARM tail-call trampolines (`ovl_trampolines.S`) with demand-loading fallback (`mml2_ovl_demand_load`).
  - `tools/dsl_fixups.py` emits `MFX1` addend fixups anchored on `mml2_ovl_desc` to work around libnds DSL dropping addends on `R_ARM_ABS32` against `arm9.elf`.
  - Sizes: smallest `st57.dsl` (3.9 KiB), median `st54.dsl` (231.4 KiB), largest `st19.dsl` (510.0 KiB), `st02.dsl` (45.7 KiB), `pl00r.dsl` (62.3 KiB), `subscn.dsl` (46.3 KiB), total 21.05 MiB.

## Key Runtime Components (`src/nds/`)
- `main_nds.c`: BlocksDS FAT + NitroFS init, sub-screen diagnostic console, MML2 frame loop.
- `disc_nds.c`: Direct raw 2352-byte Mode 2/XA single-track `.bin` reader (no `.cue`), ISO9660 PVD check, MML2 LZSS decompressor, streaming chunk unpacker (images, compressed data, models/maps, messages, sound banks), and overlay trigger.
- `ovl_nds.c`: Dynamic `.dsl` loader (`dlopen`/`dlsym`), `MFX1` fixup applier + ARM9 I/D cache flush, trampoline binder.
- `gpu_nds.c` + `gpu_tex_nds.c`: O(1) main-RAM `PacketPlace`/`PacketAt`, `libgpu` shims, NDS GX 3D Ordering Table walker (`DrawOTag`), sparse-tile VRAM texture cache.
- `coro_nds.c` + `coro_swap_arm.S`: 12 KiB cooperative task coroutines (`OpenTh`/`CloseTh`/`ChangeTh`).
- `view_distance_nds.c`: 0-BSS PS1-native replacement for Elysium's 8.5 MB PC extended draw-distance table.
- `pad_nds.c`, `card_nds.c`, `spu_nds.c`, `elysium_hooks_nds.c`: Controller, SD save files, SPU stubs, and 104 Elysium `FI*` / `Draw*UI` hooks returning 0 for original PS1 rendering.

## Milestone 1 Verification (melonDS DS Mode)
- **Test A (No Disc):** Boots cleanly to `[MISSING DISC IMAGE]` with 1,515 KiB free heap.
- **Test B (US Single-Track `.bin` on FAT32 DLDI SD):**
  - Mounts `fat:/mml2/mml2.bin`, loads `COMMON/INIT.BIN` (#7) and `COMMON/LOGO.BIN` (#8), renders Capcom logo on top screen (1,500 KiB free heap at Frame 40).
  - Transitions to Stage 02 (`ST02.BIN`, #66, 1,408 KiB free heap at Frame 250), loads `st02.dsl` + `MFX1` fixups, and renders the Stage 02 3D skybox gradient (verified running past Frame 610 with shared stage trampolines bound).

## Milestone 2 Next Steps
1. **Shared Stage Helper Binding (Lean Overlays):** When Stage 02 calls shared stage helpers via resident function-pointer tables, bind only the exact shared helpers referenced by each stage's entity/object tables (or promote the small set of cross-stage shared helpers to resident) so stages never self-unload while keeping `.dsl` overlays <= 510 KiB.
2. **GPU 2D/3D Rendering Polish:** Fix left-half Capcom logo sprite clipping/tpage binding, PS1 semi-transparency / screen fade overlay, and 3D depth/GTE perspective for full title screen -> New Game -> gameplay.
3. **Audio & Controls:** Wire ARM7/SPU ADPCM SFX & XA voice/music streaming, refine DS button/touch L2+R2 mapping, and verify memory card save/load.

## Checkpoint 2 (2026-12-18)
- **GX 3D Rendering (`src/nds/gpu_nds.c`)**: Ported mml1-nds PS1->GX polygon/rect decoding (raw_tex, sext11, subtractive fade, convex quad split, `NDS_MAX_POLYS=1950` / `NDS_MAX_VERTS=5800` cap, fixed double-DrawOTag by walking `built->orderingTable[7]` only).
- **Dialogue / Voice Stream Unblock (`src/nds/disc_nds.c`, `src/nds/elysium_hooks_nds.c`)**: Fixed `MessageTypingRests()` return signature (`int` returning `0`) and added `REQ_STREAM` + `s_stream_ticks` countdown in `disc_nds.c` so dialogue events with `MSGCMD_START_VOICE_LINE` advance cleanly instead of deadlocking `g_player.controlLock = 0x80`. Verified playable movement in opening Flutter hallway (`St:1E`).
- **Telemetry & Diagnostics (`src/nds/main_nds.c`, `src/nds/ovl_nds.c`)**: Added `defaultExceptionHandler()`, per-stage scanline profiling (`coop`, `msg`, `pal`, `draw`, `pres`), FPS counter, polygon count, `LoadImage` call counter, and overlay load counter (`g_nds_ovl_loads`).
- **Build Hygiene**: Full clean link verified (`MAKE_EXIT=0`, `mml2_nds.nds` = 849,920 bytes, 95 `.dsl` + 95 `.fix` overlays). Note: when rebuilding `arm9.elf`, clear `build/nds/ovl_elf` so all `.elf`/`.dsl` overlays stay symbol-matched with `arm9.elf`.
- **Remaining for Next Run**:
  1. Verify full 3D controls (walk/run, turn/camera, jump, shoot, touchscreen L2/R2 lock-on, pause/subscreen) + memory card save/load (`fat:/mml2/saveN.dat`) on the freshly rebuilt ROM.
  2. Integrate mml1-nds ARM7/SPU ADPCM SFX + XA music/voice driver (`NDS_SND_ASYNC`, `NDS_XA_ASYNC`, `NDS_CD_FASTSEEK`, `NDS_XA_FAST`).
  3. Apply DS-mode 67 MHz performance optimizations (integer-only GTE `ITCM_CODE` replacing `geometry_math.c` float/double math, adaptive IRQ swap cadence, word-aligned `LoadImage`, fast `memcpy`, `-O2` on hot math TUs) and measure before/after FPS.
  4. Verify official MML2 icon/banner (`assets/icon.bmp`, `mml2_r4_icon_preview.png`), record 30-60s gameplay `.mp4` with audio, and assemble clean release zip (`/workspace/mml2-nds-builds/release/mml2_nds_release.zip`, zero game data).
