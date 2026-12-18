#include "nds_sdk.h"
/* Dynamic .dsl overlay loader for MML2-NDS (4 MB DS mode).
 * Loads stage (st00..st5c), special-weapon (pl00r), and sub-screen (subscn) .dsl overlays
 * from fat:/mml2/ovl/ or nitro:/ovl/, applies MFX1 addend fixups, and binds resident trampolines. */
#include "nds_ovl.h"
#include "nds_port.h"
extern int nds_current_stage_id(void);

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

typedef struct {
    void *handle;
    const Mml2OvlDesc *desc;
    char id[16];
} NdsOvlSlot;

static NdsOvlSlot s_slots[MML2_OVL_SLOT_COUNT];
static char s_last_err[160];
uint32_t g_nds_ovl_loads = 0;

static void set_err(const char *msg) {
    snprintf(s_last_err, sizeof(s_last_err), "%s", msg ? msg : "");
}

const char *nds_ovl_last_error(void) {
    return s_last_err;
}

const char *nds_ovl_active_id(uint32_t kind) {
    if (kind >= MML2_OVL_SLOT_COUNT || !s_slots[kind].desc) return "";
    return s_slots[kind].id;
}

void nds_ovl_init(void) {
    memset(s_slots, 0, sizeof(s_slots));
    s_last_err[0] = '\0';
    for (uint32_t i = 0; i < g_ovl_trampoline_count; i++) {
        g_ovl_trampoline_targets[i] = g_ovl_trampoline_stubs[i];
    }
}

void nds_ovl_unload_slot(uint32_t kind) {
    if (kind >= MML2_OVL_SLOT_COUNT) return;
    if (s_slots[kind].desc) {
        const Mml2OvlDesc *d = s_slots[kind].desc;
        for (uint32_t i = 0; i < d->bind_count; i++) {
            uint16_t idx = d->binds[i].slot_idx;
            if (idx < g_ovl_trampoline_count) {
                g_ovl_trampoline_targets[idx] = g_ovl_trampoline_stubs[idx];
            }
        }
    }
    if (s_slots[kind].handle) {
        dlclose(s_slots[kind].handle);
        s_slots[kind].handle = NULL;
    }
    s_slots[kind].desc = NULL;
    s_slots[kind].id[0] = '\0';
}

/* Apply MFX1 sidecar addend fixups (libnds DSL loader drops addend A on R_ARM_ABS32 against arm9.elf). */
static int apply_fixups(const char *dsl_path, const void *desc_runtime_addr) {
    char fix_path[128];
    size_t len = strlen(dsl_path);
    if (len < 4 || len + 2 >= sizeof(fix_path)) return 0;
    memcpy(fix_path, dsl_path, len - 3);
    strcpy(fix_path + len - 3, "fix");

    FILE *fp = fopen(fix_path, "rb");
    if (!fp) return 0; /* no fixups needed */

    uint32_t hdr[3];
    if (fread(hdr, 4, 3, fp) != 3 || hdr[0] != 0x3158464Du) { /* "MFX1" */
        fclose(fp);
        return -1;
    }
    uint32_t anchor = hdr[1];
    uint32_t count = hdr[2];
    uintptr_t base = (uintptr_t)desc_runtime_addr - (uintptr_t)anchor;

    for (uint32_t i = 0; i < count; i++) {
        uint32_t pair[2];
        if (fread(pair, 4, 2, fp) != 2) {
            fclose(fp);
            return -1;
        }
        uint32_t off = pair[0];
        int32_t addend = (int32_t)pair[1];
        uint32_t *loc = (uint32_t *)(base + off);
        *loc = (uint32_t)((int32_t)(*loc) + addend);
    }
    fclose(fp);
    return 0;
}

static int find_manifest_index(const char *id) {
    for (uint32_t i = 0; i < g_mml2_ovl_manifest_count; i++) {
        if (strcmp(g_mml2_ovl_manifest[i].id, id) == 0) return (int)i;
    }
    return -1;
}

int nds_ovl_load_by_id(const char *id) {
    if (!id || !id[0]) return -1;
    int midx = find_manifest_index(id);
    if (midx < 0) {
        set_err("unknown overlay id");
        return -1;
    }
    uint32_t kind = g_mml2_ovl_manifest[midx].kind;
    if (kind >= MML2_OVL_SLOT_COUNT) return -1;

    if (s_slots[kind].desc && strcmp(s_slots[kind].id, id) == 0) {
        return 0; /* already loaded */
    }

    g_nds_ovl_loads++;
    nds_ovl_unload_slot(kind);
    nds_spu_reclaim(200u * 1024u);

    static const char *const kPrefixes[] = {
        "fat:/mml2/ovl/",
        "sd:/mml2/ovl/",
        "nitro:/ovl/",
    };
    char path[128];
    void *h = NULL;
    for (size_t i = 0; i < sizeof(kPrefixes) / sizeof(kPrefixes[0]); i++) {
        snprintf(path, sizeof(path), "%s%s.dsl", kPrefixes[i], id);
        h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        if (h) break;
    }
    if (!h) {
        const char *e = dlerror();

        snprintf(s_last_err, sizeof(s_last_err), "dlopen %s failed: %s", id, e ? e : "not found");
        return -1;
    }

    const Mml2OvlDesc *desc = (const Mml2OvlDesc *)dlsym(h, "mml2_ovl_desc");
    if (!desc) {
        dlclose(h);
        set_err("dlsym mml2_ovl_desc failed");
        return -1;
    }

    if (apply_fixups(path, desc) != 0) {
        dlclose(h);
        set_err("apply_fixups failed");
        return -1;
    }
    DC_FlushAll();
    IC_InvalidateAll();

    for (uint32_t i = 0; i < desc->bind_count; i++) {
        uint16_t idx = desc->binds[i].slot_idx;
        if (idx < g_ovl_trampoline_count) {
            g_ovl_trampoline_targets[idx] = desc->binds[i].fn_ptr;
        }
    }

    s_slots[kind].handle = h;
    s_slots[kind].desc = desc;
    snprintf(s_slots[kind].id, sizeof(s_slots[kind].id), "%s", id);
    return 0;
}

int nds_ovl_load_by_index(int ovl_idx) {
    if (ovl_idx < 0 || (uint32_t)ovl_idx >= g_mml2_ovl_manifest_count) return -1;
    return nds_ovl_load_by_id(g_mml2_ovl_manifest[ovl_idx].id);
}

void nds_ovl_load_for_file(const char *disc_path) {
    if (!disc_path) return;
    if (strstr(disc_path, "SUBSCN.BIN") != NULL) {
        nds_ovl_load_by_id("subscn");
        return;
    }
    if (strstr(disc_path, "PL00R") != NULL) {
        nds_ovl_load_by_id("pl00r");
        return;
    }
    const char *st = strstr(disc_path, "DAT/ST");
    if (st && isxdigit((unsigned char)st[6]) && isxdigit((unsigned char)st[7])) {
        char id[8];
        id[0] = 's';
        id[1] = 't';
        id[2] = (char)tolower((unsigned char)st[6]);
        id[3] = (char)tolower((unsigned char)st[7]);
        id[4] = '\0';
        nds_ovl_load_by_id(id);
    }
}

/* Demand-load handler called from ovl_trampolines.S when an unloaded trampoline is invoked. */
void *mml2_ovl_demand_load(uint32_t slot_idx) {
    if (slot_idx >= g_ovl_trampoline_count) {
        nds_fatal("ovl: bad trampoline slot %u", (unsigned)slot_idx);
    }
    int16_t own = g_ovl_trampoline_owner[slot_idx];
    if (own < 0) {
        int cur_st = nds_current_stage_id(); if (cur_st >= 0 && cur_st < 93) own = (int16_t)cur_st;
    }
    if (own >= 0) {
        if (nds_ovl_load_by_index(own) != 0) {
            nds_fatal("ovl: demand load %s failed: %s",
                      g_mml2_ovl_manifest[own].id, nds_ovl_last_error());
        }
    }
    void *target = g_ovl_trampoline_targets[slot_idx];
    if (!target || target == g_ovl_trampoline_stubs[slot_idx]) {
        nds_fatal("ovl: slot %u still unbound (owner=%d)", (unsigned)slot_idx, (int)own);
    }
    return target;
}
