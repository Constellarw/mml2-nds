#!/usr/bin/env python3
"""MML2-NDS build & dynamic .dsl overlay partitioner.

Modes:
  --list-rules   Emit build/nds/compile_rules.mk listing all game, port, and nds objects.
  --partition    Read build/nds/nm_all.txt, partition the 3,014 game objects into:
                   - RESIDENT (arm9.elf: SLUS_011.40 + COMMON/GAME.BIN + shared data)
                   - 93 stage overlays (st00..st5c)
                   - 1 special-weapon overlay (pl00r)
                   - 1 sub-screen overlay (subscn)
                 and emit:
                   - build/nds/gen/ovl_trampolines.S
                   - build/nds/gen/ovl_manifest.c
                   - build/nds/gen/dsl_exports.c
                   - build/nds/gen/ovl_descs/<id>_desc.c
                   - build/nds/gen/link_rules.mk
"""

import argparse
import collections
import os
import re
import sys
from pathlib import Path

# 83 files excluded by Elysium's CMakeLists.txt (replaced by platform layer)
GAME_CODE_LEFT_OUT = {
    "src/audio/audio_timer.c",
    "src/entity/effects/pl00r01_projectiles.c",
    "src/entity/effects/pl00r01_projectiles_data.c",
    "src/main/audio_stream_2.c",
    "src/main/audio_stream_requests.c",
    "src/main/disc_buffered_sectors.c",
    "src/main/disc_callbacks.c",
    "src/main/disc_command_wrappers.c",
    "src/main/disc_control_wait.c",
    "src/main/disc_decode_sectors.c",
    "src/main/disc_fade_callback.c",
    "src/main/disc_file_requests.c",
    "src/main/disc_files.c",
    "src/main/disc_flags.c",
    "src/main/disc_image_blocks.c",
    "src/main/disc_image_sectors.c",
    "src/main/disc_initialization.c",
    "src/main/disc_job_completion.c",
    "src/main/disc_music_copy.c",
    "src/main/disc_music_jobs.c",
    "src/main/disc_music_jobs_2.c",
    "src/main/disc_music_sectors.c",
    "src/main/disc_payload_copy.c",
    "src/main/disc_position.c",
    "src/main/disc_position_callback.c",
    "src/main/disc_queue.c",
    "src/main/disc_queue_dispatch.c",
    "src/main/disc_queue_maintenance.c",
    "src/main/disc_queue_maintenance_2.c",
    "src/main/disc_queue_state.c",
    "src/main/disc_read_callback.c",
    "src/main/disc_read_error.c",
    "src/main/disc_read_state.c",
    "src/main/disc_request_resume.c",
    "src/main/disc_requests.c",
    "src/main/disc_restart_loop.c",
    "src/main/disc_restart_loop_data.c",
    "src/main/disc_restart_state.c",
    "src/main/disc_restart_task.c",
    "src/main/disc_sector_callbacks.c",
    "src/main/disc_sector_copy.c",
    "src/main/disc_sector_destinations.c",
    "src/main/disc_sector_memory.c",
    "src/main/disc_sector_ring.c",
    "src/main/disc_sector_ring_data.c",
    "src/main/disc_set_location.c",
    "src/main/disc_sound_jobs.c",
    "src/main/disc_sound_sectors.c",
    "src/main/disc_state_dispatch.c",
    "src/main/disc_state_dispatch_data.c",
    "src/main/disc_stream_callbacks.c",
    "src/main/disc_stream_copy.c",
    "src/main/disc_stream_state.c",
    "src/main/disc_voice_requests.c",
    "src/main/disc_voice_requests_data.c",
    "src/main/disc_voice_state.c",
    "src/main/disc_volume.c",
    "src/main/disc_volume_rise.c",
    "src/main/exception_events.c",
    "src/main/game_loop.c",
    "src/main/memory_card.c",
    "src/main/memory_card_directory.c",
    "src/main/memory_card_events.c",
    "src/main/memory_card_file_list.c",
    "src/main/memory_card_file_transfer.c",
    "src/main/memory_card_io.c",
    "src/main/memory_card_operation.c",
    "src/main/memory_card_status.c",
    "src/main/runtime_helpers.c",
    "src/main/state_words.c",
    "src/main/thread_images.c",
    "src/main/thread_images_2.c",
    "src/system/main_thread_initialization.c",
}

# Pure-C Elysium game_platform & ps1_library sources compiled directly into arm9.elf
PORT_C_SOURCES_90 = [
    "src/port/game_platform/main_program_variables.c",
    "src/port/game_platform/game_memory.c",
    "src/port/game_platform/game_library.c",
    "src/port/game_platform/stale_values.c",
    "src/port/game_platform/drawing/map_tile.c",
    "src/port/game_platform/drawing/map_view.c",
    "src/port/game_platform/drawing/screen_ripple.c",
    "src/port/game_platform/drawing/vram_staging_commit.c",
    "src/port/game_platform/drawing/widescreen.c",
    "src/port/game_platform/sound/sound_loading.c",
    "src/port/game_platform/sound/sound_range.c",
    "src/port/game_platform/sound/spare_voices.c",
    "src/port/game_platform/screens/save_list.c",
    "src/port/game_platform/text/disc_text.c",
    "src/port/ps1_library/angles.c",
    # Replaced by integer-only ITCM/DTCM src/nds/gte_nds.c
    "src/port/ps1_library/geometry_settings.c",
    "src/port/ps1_library/library_math.c",
    "src/port/ps1_library/matrices.c",
    "src/port/ps1_library/memory_copy_and_fill.c",
    "src/port/ps1_library/square_roots.c",
]

PORT_C_SOURCES_11 = [
    "src/port/game_platform/original_stack.c",
    "src/port/game_platform/objects.c",
]

# Standard libc / libgcc symbols that arm9.elf should export if overlays reference them
LIBC_KEEP = {
    "memcpy", "memset", "memmove", "memcmp", "strlen", "strcmp", "strncmp",
    "strcpy", "strncpy", "strcat", "abs", "labs", "snprintf", "vsnprintf",
    "sprintf", "printf", "puts", "malloc", "calloc", "realloc", "free",
    "__aeabi_idiv", "__aeabi_idivmod", "__aeabi_uidiv", "__aeabi_uidivmod",
    "__aeabi_lmul", "__aeabi_llsl", "__aeabi_llsr", "__aeabi_lasr",
    "__gnu_thumb1_case_shi", "__gnu_thumb1_case_sqi",
    "__gnu_thumb1_case_uhi", "__gnu_thumb1_case_uqi",
}

def write_if_changed(path: Path, text: str):
    if path.is_file() and path.read_text(encoding="utf-8") == text:
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")


def find_game_sources(elysium_dir: Path):
    srcs = []
    src_root = elysium_dir / "src"
    for r, ds, fs in os.walk(src_root):
        ds.sort()
        rel_dir = os.path.relpath(r, elysium_dir)
        if rel_dir == "src/port" or rel_dir.startswith("src/port/"):
            ds[:] = []
            continue
        for f in sorted(fs):
            if not f.endswith(".c"):
                continue
            rel = os.path.relpath(os.path.join(r, f), elysium_dir)
            if rel in GAME_CODE_LEFT_OUT:
                continue
            srcs.append(rel)
    return srcs


def find_nds_sources(root: Path):
    c_files, s_files = [], []
    nds_dir = root / "src" / "nds"
    for r, ds, fs in os.walk(nds_dir):
        ds.sort()
        for f in sorted(fs):
            rel = os.path.relpath(os.path.join(r, f), root)
            if f.endswith(".c"):
                c_files.append(rel)
            elif f.endswith(".S"):
                s_files.append(rel)
    return c_files, s_files


def cmd_list_rules(args):
    root = Path(args.root)
    elysium = root / "third_party" / "elysium"
    build = args.build_dir
    game_srcs = find_game_sources(elysium)
    nds_c, nds_s = find_nds_sources(root)

    lines = ["# Auto-generated by tools/gen_overlays.py --list-rules"]
    game_objs = [f"{build}/obj/game/{s[:-2]}.o" for s in game_srcs]
    port90_objs = [f"{build}/obj/port90/{s[:-2]}.o" for s in PORT_C_SOURCES_90]
    port11_objs = [f"{build}/obj/port11/{s[:-2]}.o" for s in PORT_C_SOURCES_11]
    nds_objs = [f"{build}/obj/nds/{s[:-2]}.o" for s in nds_c + nds_s]

    lines.append("ALL_GAME_OBJS := " + " ".join(game_objs))
    lines.append("PORT_OBJS := " + " ".join(port90_objs + port11_objs))
    lines.append("NDS_OBJS := " + " ".join(nds_objs))
    lines.append("")
    write_if_changed(Path(args.out), "\n".join(lines) + "\n")
    print(f"gen_overlays: wrote {args.out} ({len(game_objs)} game, {len(port90_objs)+len(port11_objs)} port, {len(nds_objs)} nds)")


def region_of_addr(a: int) -> str:
    if a < 0x800E7000:
        return "RESIDENT"
    if a < 0x8010A000:
        return "STAGE"
    if a < 0x80110000:
        return "PL00R"
    return "SUBSCN"


def parse_stage_tables(elysium: Path):
    def extract_93(rel_path, arr_name):
        txt = (elysium / rel_path).read_text(encoding="utf-8", errors="ignore")
        idx = txt.find(arr_name)
        if idx < 0:
            raise RuntimeError(f"Could not find {arr_name} in {rel_path}")
        eq = txt.find("=", idx)
        lb = txt.find("{", eq)
        rb = txt.find("};", lb)
        body = re.sub(r"/\*.*?\*/", "", txt[lb + 1 : rb], flags=re.S)
        items = [x.strip() for x in body.split(",") if x.strip()][:93]
        if len(items) != 93:
            raise RuntimeError(f"{arr_name} has {len(items)} items, expected 93")
        return items

    setups = extract_93("src/scene/scene_transition_data.c", "g_stageSetups[")
    enters = extract_93("src/scene/area_loading_data.c", "g_enterAreaByStage[")
    updaters = extract_93("src/scene/event_scene_timelines_data.c", "g_stageUpdaters[")
    return setups, enters, updaters


def cmd_partition(args):
    root = Path(args.root)
    elysium = root / "third_party" / "elysium"
    build = args.build_dir
    gen_dir = Path(args.out_dir)
    gen_dir.mkdir(parents=True, exist_ok=True)
    (gen_dir / "ovl_descs").mkdir(parents=True, exist_ok=True)

    # 1. Parse nm_all.txt
    obj_prefix = f"{build}/obj/game/"
    game_defs = collections.defaultdict(set)    # rel -> set((sym, typ))
    game_undefs = collections.defaultdict(set)  # rel -> set(sym)
    sym2def = {}                                # sym -> rel
    sym2typ = {}                                # sym -> typ
    rt_defs = set()                             # symbols defined in port + nds objs
    rt_undefs = set()                           # symbols referenced by port + nds objs

    with open(args.nm_file, "r", encoding="utf-8") as fh:
        for line in fh:
            if ":" not in line:
                continue
            obj_path, rest = line.split(":", 1)
            parts = rest.split()
            if len(parts) < 2:
                continue
            sym, typ = parts[0], parts[1]
            if obj_path.startswith(obj_prefix) and obj_path.endswith(".o"):
                rel = obj_path[len(obj_prefix):-2] + ".c"
                if typ == "U":
                    game_undefs[rel].add(sym)
                else:
                    game_defs[rel].add((sym, typ))
                    if sym not in sym2def or (sym2typ[sym] == "C" and typ != "C"):
                        sym2def[sym] = rel
                        sym2typ[sym] = typ
            else:
                if typ == "U":
                    rt_undefs.add(sym)
                else:
                    rt_defs.add(sym)

    game_srcs = sorted(set(game_defs.keys()) | set(game_undefs.keys()))

    # 2. Classify each game .c file by PS1 addresses & FileTable .BIN names
    file_reg = {}
    file_st_bins = collections.defaultdict(set)  # rel -> set of stage indices 0..92
    sym_ft_stages = collections.defaultdict(set)  # sym -> set of stage indices from FileTable initializers
    ft_entry_re = re.compile(r'"DAT/ST([0-9A-Fa-f]{2})[^"]*"')
    ident_re = re.compile(r'\b([A-Za-z_][A-Za-z0-9_]*)\b')
    addr_re = re.compile(r"0x(80[0-9A-Fa-f]{6})")
    bin_re = re.compile(r'"([A-Z0-9_/]+.BIN)"')
    st_bin_re = re.compile(r"^DAT/ST([0-9A-F]{2})")

    for rel in game_srcs:
        txt = (elysium / rel).read_text(encoding="utf-8", errors="ignore")
        # Map symbols referenced inside per-stage FileTable initializers to their stage
        for block in txt.split("};"):
            m_st = ft_entry_re.findall(block)
            if not m_st:
                continue
            st_idxs = {int(x, 16) for x in m_st if 0 <= int(x, 16) < 93}
            if 1 <= len(st_idxs) <= 4:
                for ident in ident_re.findall(block):
                    if ident in sym2def:
                        sym_ft_stages[ident] |= st_idxs
        c = collections.Counter()
        for b in bin_re.findall(txt):
            if b.startswith("DAT/ST"):
                c["STAGE"] += 10000
                m = st_bin_re.match(b)
                if m:
                    idx = int(m.group(1), 16)
                    if 0 <= idx < 93:
                        file_st_bins[rel].add(idx)
            elif "PL00R" in b:
                c["PL00R"] += 100000
            elif "SUBSCN" in b:
                c["SUBSCN"] += 100000
            elif b in ("COMMON/GAME.BIN", "SLUS_011.40"):
                c["RESIDENT"] += 100000
        for a_hex in addr_re.findall(txt):
            c[region_of_addr(int(a_hex, 16))] += 1
        if rel in ("src/scene/event_scene_runners_data.c", "src/scene/event_scene_timelines_data.c", "src/scene/state_runners_data.c", "src/scene/scene_transition_data.c", "src/scene/area_loading_data.c", "src/scene/events/stage_53_event_62.c", "src/scene/state_runners_2.c", "src/entity/effects/stage_units.c", "src/system/empty_functions.c", "src/entity/objects/flutter_fire_2.c", "src/entity/objects/flutter_explosion_fire_2.c", "src/entity/machines/bonne_tank.c", "src/entity/objects/stalactite.c", "src/scene/state_runners.c"):
            file_reg[rel] = "RESIDENT"
        else:
            file_reg[rel] = c.most_common(1)[0][0] if c else "UNKNOWN"

    # Propagate UNKNOWN from callees/callers; remaining UNKNOWN go to RESIDENT
    for _ in range(6):
        for rel in game_srcs:
            if file_reg[rel] != "UNKNOWN":
                continue
            c = collections.Counter()
            for sym in game_undefs[rel]:
                d = sym2def.get(sym)
                if d and file_reg[d] != "UNKNOWN":
                    c[file_reg[d]] += 1
            if c:
                file_reg[rel] = c.most_common(1)[0][0]
    for rel in game_srcs:
        if file_reg[rel] == "UNKNOWN":
            file_reg[rel] = "RESIDENT"

    # 3. Promote any non-RESIDENT file whose DATA symbol is referenced by RESIDENT or RT
    #    (and iterate until fixed point so zero data crosses RESIDENT -> overlay)
    changed = True
    promoted = set()
    while changed:
        changed = False
        res_undefs = set(rt_undefs)
        for rel in game_srcs:
            if file_reg[rel] == "RESIDENT":
                res_undefs |= game_undefs[rel]
        for sym in res_undefs:
            d = sym2def.get(sym)
            if d and file_reg[d] != "RESIDENT" and sym2typ[sym] != "T":
                file_reg[d] = "RESIDENT"
                promoted.add(d)
                changed = True

    # 4. Build overlays using symbol-level --gc-sections against libstage_all.a!
    setups, enters, updaters = parse_stage_tables(elysium)

    stage_files_set = {r for r in game_srcs if file_reg[r] == "STAGE"}
    pl00r_files_set = {r for r in game_srcs if file_reg[r] == "PL00R"}
    subscn_files_set = {r for r in game_srcs if file_reg[r] == "SUBSCN"}

    # Propagate file_st_bins from _data.c to companion .c and from stage seeds (1-hop) so event runners know their stage
    for i in range(93):
        for fn in (setups[i], enters[i], updaters[i]):
            if fn and fn not in ("0", "NULL"):
                d = sym2def.get(fn)
                if d and d in stage_files_set:
                    file_st_bins[d].add(i)
    for r in list(stage_files_set):
        if r.endswith("_data.c") and file_st_bins[r]:
            base = r[:-7] + ".c"
            if base in stage_files_set:
                file_st_bins[base] |= file_st_bins[r]
            # Also any file referencing symbols in this _data.c
            data_syms = {s for s, _ in game_defs[r]}
            for r2 in stage_files_set:
                if game_undefs[r2] & data_syms:
                    file_st_bins[r2] |= file_st_bins[r]

    # Propagate stage ownership to StartEventScene(EVENT_SCENE_*_XX) event files so running a stage's
    # event scene (e.g. St:08 CalincaEvent4F / CalincaEvent55) never falls back to st00 and evicts the stage.
    ev_call_re = re.compile(r"StartEventScene\s*\(\s*(?:EVENT_SCENE_[A-Z0-9_]*_([0-9A-Fa-f]{2})|0x([0-9A-Fa-f]{1,2}))\s*\)")
    ev_file_re = re.compile(r"^src/scene/events/.*_event_([0-9a-f]{2})(?:_[0-9]+)?(?:_data)?\.c$")
    ev_files_by_hex = collections.defaultdict(list)
    for r in game_srcs:
        m_ev = ev_file_re.match(r)
        if m_ev:
            ev_files_by_hex[m_ev.group(1).lower()].append(r)
    for r in list(stage_files_set):
        if not file_st_bins[r]:
            continue
        rtxt = (elysium / r).read_text(encoding="utf-8", errors="ignore")
        for m1, m2 in ev_call_re.findall(rtxt):
            hx = (m1 or m2).lower().zfill(2)
            for evr in ev_files_by_hex.get(hx, ()):
                file_st_bins[evr] |= file_st_bins[r]

    # Fixed-point promotion of any RESIDENT/RT -> non-RESIDENT DATA reference
    resident_srcs = sorted(r for r in game_srcs if file_reg[r] == "RESIDENT")
    while True:
        promo_now = set()
        ru = set(rt_undefs)
        for r in resident_srcs:
            ru |= game_undefs[r]
        for sym in ru:
            d = sym2def.get(sym)
            if d and file_reg[d] != "RESIDENT" and sym2typ[sym] != "T":
                promo_now.add(d)
        # Also promote cross-kind overlay data refs (e.g. SUBSCN -> STAGE data or STAGE -> PL00R data)
        for kind_set in (stage_files_set, pl00r_files_set, subscn_files_set):
            local_defs = set()
            ku = set()
            for r in kind_set:
                for sym, _ in game_defs[r]:
                    local_defs.add(sym)
                ku |= game_undefs[r]
            for sym in ku - local_defs:
                d = sym2def.get(sym)
                if d and file_reg[d] != "RESIDENT" and sym2typ[sym] != "T":
                    promo_now.add(d)
        if not promo_now:
            break
        for d in promo_now:
            file_reg[d] = "RESIDENT"
            promoted.add(d)
            stage_files_set.discard(d)
            pl00r_files_set.discard(d)
            subscn_files_set.discard(d)
        resident_srcs = sorted(r for r in game_srcs if file_reg[r] == "RESIDENT")

    # Identify all functions in overlays called from RESIDENT/RT or across overlay kinds -> trampolines
    res_undefs = set(rt_undefs)
    for r in resident_srcs:
        res_undefs |= game_undefs[r]

    trampoline_syms = set()
    for sym in res_undefs:
        d = sym2def.get(sym)
        if d and file_reg[d] != "RESIDENT" and sym2typ[sym] == "T" and sym not in rt_defs:
            trampoline_syms.add(sym)

    for kind_set in (stage_files_set, pl00r_files_set, subscn_files_set):
        local_defs = set()
        ku = set()
        for r in kind_set:
            for sym, _ in game_defs[r]:
                local_defs.add(sym)
            ku |= game_undefs[r]
        for sym in ku - local_defs:
            d = sym2def.get(sym)
            if d and file_reg[d] != "RESIDENT" and sym2typ[sym] == "T":
                trampoline_syms.add(sym)

    # Ensure every stage setup/enter/updater in STAGE is a trampoline
    for i in range(93):
        for fn in (setups[i], enters[i], updaters[i]):
            if fn and fn not in ("0", "NULL"):
                d = sym2def.get(fn)
                if d and d in stage_files_set:
                    trampoline_syms.add(fn)

    # Assign each trampoline symbol to its owning overlay(s):
    # overlays 0..92 = st00..st5c, 93 = pl00r, 94 = subscn
    ovl_ids = [f"st{i:02x}" for i in range(93)] + ["pl00r", "subscn"]
    ovl_kinds = [0] * 93 + [1, 2]
    ovl_binds = [[] for _ in range(95)]
    ovl_sym_owners = collections.defaultdict(list)

    # Direct stage roots first
    stage_root_owner = collections.defaultdict(set)
    for i in range(93):
        for fn in (setups[i], enters[i], updaters[i]):
            if fn and fn not in ("0", "NULL") and sym2def.get(fn) in stage_files_set:
                stage_root_owner[fn].add(i)

    # Any STAGE trampoline with no stage assignment -> promote its file? Wait: if it's a tiny shared helper
    # (not a stage setup/enter), check file_st_bins first; if still none, promote to RESIDENT so it never fails demand-load!
    unowned_stage_files = set()
    for sym in list(trampoline_syms):
        d = sym2def[sym]
        reg = file_reg[d]
        if reg == "STAGE":
            owners = set(stage_root_owner.get(sym, ())) | set(file_st_bins.get(d, ())) | set(sym_ft_stages.get(sym, ()))
            if not owners:
                unowned_stage_files.add(d)

    if unowned_stage_files:
        for d in unowned_stage_files:
            file_reg[d] = "RESIDENT"
            promoted.add(d)
            stage_files_set.discard(d)
        resident_srcs = sorted(r for r in game_srcs if file_reg[r] == "RESIDENT")
        # Re-run data promotion for newly promoted files
        while True:
            promo_now = set()
            ru = set(rt_undefs)
            for r in resident_srcs:
                ru |= game_undefs[r]
            for sym in ru:
                d = sym2def.get(sym)
                if d and file_reg[d] != "RESIDENT" and sym2typ[sym] != "T":
                    promo_now.add(d)
            if not promo_now:
                break
            for d in promo_now:
                file_reg[d] = "RESIDENT"
                promoted.add(d)
                stage_files_set.discard(d)
                pl00r_files_set.discard(d)
                subscn_files_set.discard(d)
            resident_srcs = sorted(r for r in game_srcs if file_reg[r] == "RESIDENT")

        # Recompute trampoline_syms after promotion
        res_undefs = set(rt_undefs)
        for r in resident_srcs:
            res_undefs |= game_undefs[r]
        trampoline_syms = set()
        for sym in res_undefs:
            d = sym2def.get(sym)
            if d and file_reg[d] != "RESIDENT" and sym2typ[sym] == "T" and sym not in rt_defs:
                trampoline_syms.add(sym)
        for kind_set in (stage_files_set, pl00r_files_set, subscn_files_set):
            local_defs = set()
            ku = set()
            for r in kind_set:
                for sym, _ in game_defs[r]:
                    local_defs.add(sym)
                ku |= game_undefs[r]
            for sym in ku - local_defs:
                d = sym2def.get(sym)
                if d and file_reg[d] != "RESIDENT" and sym2typ[sym] == "T":
                    trampoline_syms.add(sym)

    trampoline_list = sorted(trampoline_syms)
    tramp_idx = {sym: i for i, sym in enumerate(trampoline_list)}

    for sym in trampoline_list:
        d = sym2def[sym]
        reg = file_reg[d]
        if reg == "PL00R":
            ovl_binds[93].append((tramp_idx[sym], sym))
            ovl_sym_owners[sym].append(93)
        elif reg == "SUBSCN":
            ovl_binds[94].append((tramp_idx[sym], sym))
            ovl_sym_owners[sym].append(94)
        elif reg == "STAGE":
            owners = set(stage_root_owner.get(sym, ())) | set(file_st_bins.get(d, ())) | set(sym_ft_stages.get(sym, ()))
            # Symbol-level co-binding: if a per-stage *_data.c table (referencing <= 4 stages)
            # contains this STAGE trampoline alongside stage-specific functions, bind this symbol
            # into those stages too so calling it via the table never unloads the active stage.
            for r_dat in game_srcs:
                if not r_dat.endswith("_data.c"):
                    continue
                if sym not in game_undefs[r_dat]:
                    continue
                co_stages = set(file_st_bins.get(r_dat, ()))
                m_st = re.search(r"stage_([0-9a-fA-F]{2})", r_dat)
                if m_st:
                    idx_st = int(m_st.group(1), 16)
                    if 0 <= idx_st < 93:
                        co_stages.add(idx_st)
                if not co_stages:
                    for peer in game_undefs[r_dat]:
                        pd = sym2def.get(peer)
                        if pd and pd in stage_files_set:
                            co_stages |= set(stage_root_owner.get(peer, ())) | set(file_st_bins.get(pd, ()))
                if 1 <= len(co_stages) <= 4:
                    owners |= co_stages
            owners = sorted(owners)
            if not owners:
                # Fallback: bind in st00 so it's valid
                owners = [0]
            for i in owners:
                ovl_binds[i].append((tramp_idx[sym], sym))
                ovl_sym_owners[sym].append(i)

    # 6. Collect ALL arm9.elf symbols referenced by any overlay object (for dsl_exports.c)
    res_game_defs = set()
    for r in resident_srcs:
        for sym, _ in game_defs[r]:
            res_game_defs.add(sym)
    arm9_avail = res_game_defs | rt_defs | trampoline_syms | LIBC_KEEP

    dsl_needed = set()
    for kind_set in (stage_files_set, pl00r_files_set, subscn_files_set):
        local_defs = set()
        ku = set()
        for r in kind_set:
            for sym, _ in game_defs[r]:
                local_defs.add(sym)
            ku |= game_undefs[r]
        for sym in ku - local_defs:
            if sym in arm9_avail or sym.startswith("__aeabi_") or sym.startswith("__gnu_thumb1_"):
                dsl_needed.add(sym)

    # 7. Emit build/nds/gen/ovl_trampolines.S
    asm = [
        "/* Auto-generated by tools/gen_overlays.py --partition */",
        "    .syntax unified",
        "    .arm",
        "    .text",
        "    .align 2",
        "    .extern g_ovl_trampoline_targets",
        "    .extern mml2_ovl_demand_load",
        "",
        "    .global mml2_ovl_slow_common",
        "    .type mml2_ovl_slow_common, %function",
        "mml2_ovl_slow_common:",
        "    stmdb   sp!, {r0-r3, r4, lr}",
        "    mov     r0, ip",
        "    bl      mml2_ovl_demand_load",
        "    mov     ip, r0",
        "    ldmia   sp!, {r0-r3, r4, lr}",
        "    bx      ip",
        "",
    ]
    for i, sym in enumerate(trampoline_list):
        asm.append(f"    .global {sym}")
        asm.append(f"    .type {sym}, %function")
        asm.append(f"{sym}:")
        asm.append(f"    ldr     ip, .L_t_{i}")
        asm.append(f"    ldr     ip, [ip]")
        asm.append(f"    bx      ip")
        asm.append(f".L_t_{i}:")
        asm.append(f"    .word   g_ovl_trampoline_targets + {i * 4}")
    asm.append("")
    for i in range(len(trampoline_list)):
        lo = i & 0xFF
        hi = i & 0xFF00
        asm.append(f"    .global mml2_ovl_stub_{i}")
        asm.append(f"    .type mml2_ovl_stub_{i}, %function")
        asm.append(f"mml2_ovl_stub_{i}:")
        asm.append(f"    mov     ip, #{lo}")
        if hi:
            asm.append(f"    add     ip, ip, #{hi}")
        asm.append(f"    b       mml2_ovl_slow_common")
    asm.append("")
    write_if_changed(gen_dir / "ovl_trampolines.S", "\n".join(asm))

    # 8. Emit build/nds/gen/ovl_manifest.c
    mc = [
        "/* Auto-generated by tools/gen_overlays.py --partition */",
        '#include "nds_ovl.h"',
        "",
    ]
    for i in range(len(trampoline_list)):
        mc.append(f"extern void mml2_ovl_stub_{i}(void);")
    mc.append("")
    mc.append(f"const uint32_t g_ovl_trampoline_count = {len(trampoline_list)}u;")
    mc.append(f"void *g_ovl_trampoline_targets[{max(1, len(trampoline_list))}] = {{")
    for i in range(len(trampoline_list)):
        mc.append(f"    (void *)mml2_ovl_stub_{i},")
    mc.append("};")
    mc.append("")
    mc.append(f"void *const g_ovl_trampoline_stubs[{max(1, len(trampoline_list))}] = {{")
    for i in range(len(trampoline_list)):
        mc.append(f"    (void *)mml2_ovl_stub_{i},")
    mc.append("};")
    mc.append("")
    mc.append(f"const int16_t g_ovl_trampoline_owner[{max(1, len(trampoline_list))}] = {{")
    for sym in trampoline_list:
        owners = ovl_sym_owners.get(sym, [])
        own = owners[0] if len(owners) == 1 else -1
        mc.append(f"    {own}, /* {sym} */")
    mc.append("};")
    mc.append("")
    mc.append(f"const Mml2OvlManifestEntry g_mml2_ovl_manifest[{len(ovl_ids)}] = {{")
    for oid, kind in zip(ovl_ids, ovl_kinds):
        mc.append(f'    {{ "{oid}", {kind}u }},')
    mc.append("};")
    mc.append(f"const uint32_t g_mml2_ovl_manifest_count = {len(ovl_ids)}u;")
    mc.append("")
    write_if_changed(gen_dir / "ovl_manifest.c", "\n".join(mc))

    # 9. Emit build/nds/gen/dsl_exports.c
    ex = [
        "/* Auto-generated by tools/gen_overlays.py --partition */",
        "/* Keeps arm9.elf symbols referenced by dynamic .dsl overlays alive under --gc-sections. */",
    ]
    sorted_exports = sorted(dsl_needed)
    for sym in sorted_exports:
        ex.append(f"extern char {sym}[];")
    ex.append("")
    ex.append('__attribute__((used, section(".rodata.mml2_dsl_exports")))')
    ex.append(f"const void *const mml2_dsl_exports[{max(1, len(sorted_exports))}] = {{")
    for sym in sorted_exports:
        ex.append(f"    (const void *){sym},")
    ex.append("};")
    ex.append("")
    write_if_changed(gen_dir / "dsl_exports.c", "\n".join(ex))

    # 10. Emit per-overlay descriptor C files + link_rules.mk using shared archives + --gc-sections!
    lk = ["# Auto-generated by tools/gen_overlays.py --partition"]
    res_objs = [f"{build}/obj/game/{r[:-2]}.o" for r in resident_srcs]
    stage_objs = [f"{build}/obj/game/{r[:-2]}.o" for r in sorted(stage_files_set)]
    pl00r_objs = [f"{build}/obj/game/{r[:-2]}.o" for r in sorted(pl00r_files_set)]
    subscn_objs = [f"{build}/obj/game/{r[:-2]}.o" for r in sorted(subscn_files_set)]

    lk.append("RESIDENT_GAME_OBJS := " + " ".join(res_objs))
    lk.append("STAGE_ALL_OBJS := " + " ".join(stage_objs))
    lk.append("PL00R_ALL_OBJS := " + " ".join(pl00r_objs))
    lk.append("SUBSCN_ALL_OBJS := " + " ".join(subscn_objs))
    lk.append("")
    lk.append(f"{build}/ovl_elf/libstage_all.a: $(STAGE_ALL_OBJS)")
    lk.append("	@mkdir -p $(dir $@)")
    lk.append("	@rm -f $@")
    lk.append("	$(AR) rcs $@ $^")
    lk.append(f"{build}/ovl_elf/libpl00r_all.a: $(PL00R_ALL_OBJS)")
    lk.append("	@mkdir -p $(dir $@)")
    lk.append("	@rm -f $@")
    lk.append("	$(AR) rcs $@ $^")
    lk.append(f"{build}/ovl_elf/libsubscn_all.a: $(SUBSCN_ALL_OBJS)")
    lk.append("	@mkdir -p $(dir $@)")
    lk.append("	@rm -f $@")
    lk.append("	$(AR) rcs $@ $^")
    lk.append("")

    for ovl_idx, (oid, kind) in enumerate(zip(ovl_ids, ovl_kinds)):
        binds = sorted(set(ovl_binds[ovl_idx]))
        dc = [
            "/* Auto-generated by tools/gen_overlays.py --partition */",
            '#include "nds_ovl.h"',
        ]
        for _, sym in binds:
            dc.append(f"extern void {sym}(void);")
        dc.append("")
        dc.append(f"static const Mml2OvlBind s_binds[{max(1, len(binds))}] = {{")
        if binds:
            for sidx, sym in binds:
                dc.append(f"    {{ {sidx}u, (void *){sym} }},")
        else:
            dc.append("    { 0u, (void *)0 },")
        dc.append("};")
        dc.append("")
        dc.append("const Mml2OvlDesc mml2_ovl_desc = {")
        dc.append(f'    "{oid}",')
        dc.append(f"    {kind}u,")
        dc.append(f"    {len(binds)}u,")
        dc.append("    s_binds")
        dc.append("};")
        dc.append("")
        write_if_changed(gen_dir / "ovl_descs" / f"{oid}_desc.c", "\n".join(dc))

        desc_obj = f"{build}/obj/gen/ovl_descs/{oid}_desc.o"
        lib_a = (f"{build}/ovl_elf/libstage_all.a" if kind == 0 else
                 f"{build}/ovl_elf/libpl00r_all.a" if kind == 1 else
                 f"{build}/ovl_elf/libsubscn_all.a")
        lk.append(f"{build}/ovl_elf/{oid}.elf: {desc_obj} {lib_a}")
        lk.append("	@mkdir -p $(dir $@)")
        lk.append("	$(CC) $(DSL_LDFLAGS) -Wl,--gc-sections -Wl,-u,mml2_ovl_desc $< -Wl,--start-group " + lib_a + " -Wl,--end-group -o $@")
        lk.append(f"$(SD_OVL)/{oid}.dsl: {build}/ovl_elf/{oid}.elf {build}/arm9.elf")
        lk.append("	@mkdir -p $(dir $@)")
        lk.append("	$(DSLTOOL) -i $< -o $@ -m $(BUILD)/arm9.elf")
        lk.append("	$(PYTHON) tools/dsl_fixups.py $< $(basename $@).fix")
        lk.append("")

    lk.append("OVL_IDS := " + " ".join(ovl_ids))
    lk.append("ALL_OVL_ELFS := " + " ".join(f"{build}/ovl_elf/{oid}.elf" for oid in ovl_ids))
    lk.append("ALL_OVL_DSLS := " + " ".join(f"$(SD_OVL)/{oid}.dsl" for oid in ovl_ids))
    lk.append("")
    write_if_changed(gen_dir / "link_rules.mk", "\n".join(lk))

    print(
        f"gen_overlays: resident={len(resident_srcs)} files (promoted={len(promoted)}), "
        f"stage={len(stage_files_set)}, pl00r={len(pl00r_files_set)}, subscn={len(subscn_files_set)}, "
        f"overlays={len(ovl_ids)}, trampolines={len(trampoline_list)}, dsl_exports={len(sorted_exports)}"
    )


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", default=".")
    ap.add_argument("--build-dir", default="build/nds")
    ap.add_argument("--list-rules", action="store_true")
    ap.add_argument("--out", default="build/nds/compile_rules.mk")
    ap.add_argument("--partition", action="store_true")
    ap.add_argument("--nm-file", default="build/nds/nm_all.txt")
    ap.add_argument("--out-dir", default="build/nds/gen")
    args = ap.parse_args()
    if args.list_rules:
        cmd_list_rules(args)
    elif args.partition:
        cmd_partition(args)
    else:
        ap.error("Specify --list-rules or --partition")


if __name__ == "__main__":
    main()
