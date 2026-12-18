#ifndef MML2_NDS_OVL_H
#define MML2_NDS_OVL_H

#include <stdint.h>

#define MML2_OVL_SLOT_COUNT 3

typedef enum {
    MML2_OVL_STAGE  = 0, /* 93 stage overlays: st00..st5c */
    MML2_OVL_PL00R  = 1, /* special weapon overlay: pl00r */
    MML2_OVL_SUBSCN = 2  /* sub-screen overlay: subscn */
} Mml2OvlKind;

typedef struct {
    uint16_t slot_idx;
    void *fn_ptr;
} Mml2OvlBind;

typedef struct {
    const char *id;
    uint32_t kind;
    uint32_t bind_count;
    const Mml2OvlBind *binds;
} Mml2OvlDesc;

typedef struct {
    const char *id;
    uint32_t kind;
} Mml2OvlManifestEntry;

extern const uint32_t g_ovl_trampoline_count;
extern void *g_ovl_trampoline_targets[];
extern void *const g_ovl_trampoline_stubs[];
extern const int16_t g_ovl_trampoline_owner[];
extern const Mml2OvlManifestEntry g_mml2_ovl_manifest[];
extern const uint32_t g_mml2_ovl_manifest_count;

void nds_ovl_init(void);
int nds_ovl_load_by_id(const char *id);
int nds_ovl_load_by_index(int ovl_idx);
void nds_ovl_load_for_file(const char *disc_path);
void nds_ovl_unload_slot(uint32_t kind);
const char *nds_ovl_active_id(uint32_t kind);
const char *nds_ovl_last_error(void);
void *mml2_ovl_demand_load(uint32_t slot_idx);

#endif
