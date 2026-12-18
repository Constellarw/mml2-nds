# Mega Man Legends 2 — Nintendo DS Port (MML2-NDS)

Native Nintendo DS (DS mode: ARM9 67 MHz, 4 MB RAM, R4 / DLDI flashcard) port of **Mega Man Legends 2** (US, `SLUS-01140`), built on top of the [Elysium](https://github.com/elysium-mml2/elysium) C decompilation and reusing the BlocksDS runtime & GX 3D texture cache from `mml1-nds`.

> **No game data is included in this repository.** You must provide your own legally dumped US PlayStation disc image of *Mega Man Legends 2* (`SLUS-01140`).

## Target Hardware
- **Nintendo DS / DS Lite / DSi / DSi XL / 3DS in DS mode** (ARM9 67 MHz, 4 MB Main RAM, R4 / DLDI flashcard).
- Uses Elysium's native C memory model (resident globals + 976 KiB `g_fileMemory`, no 2 MB `ps1ram` arena) plus 95 BlocksDS dynamic `.dsl` overlays.

## SD Card Layout (R4 / Flashcard)
Copy the built files and your raw single-track `.bin` disc image (no `.cue` required):
```
/mml2_nds.nds
/mml2/mml2.bin            # Raw 2352-byte Mode 2/XA single-track US disc image (SLUS-01140)
/mml2/ovl/*.dsl           # 95 dynamic overlays (st00..st5c, pl00r, subscn)
/mml2/ovl/*.fix           # MFX1 relocation addend sidecars for each .dsl
```
Memory card saves are stored in `/mml2/save1.dat` .. `/mml2/save10.dat`.

## Building
Requires **BlocksDS** (`/opt/wonderful/thirdparty/blocksds/core`), `arm-none-eabi-gcc`, `dsltool`, `ndstool`, and Python 3:
```bash
make nds
```
Outputs:
- `build/nds/mml2_nds.nds` (ROM)
- `build/nds/sd_card/mml2/ovl/*.dsl` & `*.fix` (95 dynamic overlays)

## Current Status (Milestone 1)
- **Compiles & links cleanly** with zero unresolved symbols (3,014 Elysium game `.c` files + 23 pure-C port files + 12 NDS runtime files).
- **ROM size:** `839,680 B` (820.0 KiB).
- **DS 4 MB RAM headroom:** Static end `0x02204C4C` (2,067.1 KiB) -> **1,553,332 B (1,516.9 KiB / 1.48 MiB) free heap** at boot.
- **95 `.dsl` overlays:** `3.9 KiB` smallest (`st57.dsl`), `231.4 KiB` median (`st54.dsl`), `510.0 KiB` largest (`st19.dsl`), `21.05 MiB` total (`st02.dsl` 45.7 KiB, `pl00r.dsl` 62.3 KiB, `subscn.dsl` 46.3 KiB).
- **Real-disc boot verified in melonDS (DS mode):**
  - Clean `[MISSING DISC IMAGE]` screen when no disc is present.
  - With US single-track `.bin`: mounts FAT32, validates ISO9660 PVD, boots `InitializeGameRuntime()` + cooperative task coroutine, loads `COMMON/INIT.BIN` & `COMMON/LOGO.BIN`, renders the Capcom logo on the top screen via NDS GX 3D, transitions into Stage 02 (`ST02.BIN`), and demand-loads `st02.dsl` + `MFX1` fixups.

## License & Attribution
- Licensed under **GNU General Public License v3.0 (GPL-3.0)** (see `LICENSE`).
- Game decompilation derived from **Elysium** (GPL-3.0) in `third_party/elysium/`.
- Nintendo DS runtime, GX texture cache (`gpu_tex_nds.c`), and overlay tooling adapted from **mml1-nds** (MIT).
