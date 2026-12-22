#include "gpu_tex_nds.h"

#include "nds_sdk.h"
extern u32 g_nds_tex_format;
extern u32 g_nds_pal_format;
#define nds_gx_tex_format(v) (g_nds_tex_format = (v))
#define nds_gx_pal_format(v) (g_nds_pal_format = (v))
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* See gpu_tex_nds.h for the design. */

#define TILE_W 64u
#define TILE_H 16u
#define TILE_HW (TILE_W * TILE_H)          /* 1024 halfwords = 2 KiB */
#define TILES_X 16u
#define TILES_Y 32u
#define REGIONS 32u                         /* 64 x 256 pixel regions: 16 columns x 2 rows */

/* a unit is 4 KiB: 32 rows (a band) of a 4bpp page. An entry holds a run of bands, as many as the polygons that use it
 * sample (v range), times the width: 4bpp 1, 8bpp 2, 15bpp n units a band. */
#define SLOTS_PER_HALF 128u
#define SLOT_BYTES 0x1000u
#define BAND_ROWS 32u
#define LCD_TEX_BASE 0x06800000u            /* A, B, C, D are contiguous in LCD mode */
#define LCD_PAL_BASE 0x06890000u            /* F, G are contiguous in LCD mode */
#define PAL_HALF_BYTES 0x4000u

#define PAL4_ENTRIES 384u                   /* 384 x 32 B = 12 KiB */
#define PAL8_ENTRIES 8u                     /* 8 x 512 B = 4 KiB, after the 4bpp pool */
#define PAL8_BASE (PAL4_ENTRIES * 32u)
#define PAL4_PROBE 16u

typedef struct {
    u8 valid;
    u8 head;      /* first slot of an entry */
    u8 owner;     /* head slot index this slot belongs to */
    u8 cx, cy, tp, nslots;
    u8 nw;        /* width in 64-texel regions (15bpp n) or the 4bpp/8bpp page's 1/2 */
    u8 vh;        /* bands held: (first << 3) | last, 32-row bands 0..7 */
    u8 remap;     /* non-zero 0x0000 CLUT entries remapped to index 0 */
    u16 clut;     /* tp 3 or remap: the CLUT used during upload */
    u32 gen;
    u32 age;
    u32 frame;
    u32 cons_frame; /* last frame a consolidation of this page into one hull entry was tried from this entry */
} TexSlot;

typedef struct {
    u16 clut;
    u16 zmask;    /* 4bpp: bit i set iff CLUT entry i == 0x0000 */
    u8 valid;
    u8 t0;        /* entry 0 is 0x0000: index 0 transparent */
    u32 gen;
    u32 age;
    u32 frame;
} PalEntry;

static u16 *s_tile[TILES_X * TILES_Y];
static u16 s_tile_nib_mask[TILES_X * TILES_Y];
static u32 s_tile_nib_gen[TILES_X * TILES_Y];
static u32 s_region_gen[REGIONS];

static u16 page_band_nib_mask(u8 cx, u8 cy, u32 lo, u32 hi) {
    u32 reg = (u32)cy * 16u + cx;
    u32 rg = s_region_gen[reg];
    u16 mask = 0;
    for (u32 tr = lo * 2u; tr <= hi * 2u + 1u; tr++) {
        u32 ti = ((u32)cy * 16u + tr) * TILES_X + cx;
        if (rg == 0u || s_tile_nib_gen[ti] != rg) {
            u16 m = 0;
            const u32 *t = (const u32 *)s_tile[ti];
            if (t) {
                for (u32 k = 0; k < TILE_HW / 2u; k++) {
                    u32 w = t[k];
                    m |= (u16)((1u << (w & 15u)) | (1u << ((w >> 4) & 15u)) |
                               (1u << ((w >> 8) & 15u)) | (1u << ((w >> 12) & 15u)) |
                               (1u << ((w >> 16) & 15u)) | (1u << ((w >> 20) & 15u)) |
                               (1u << ((w >> 24) & 15u)) | (1u << (w >> 28)));
                    if (m == 0xFFFFu) break;
                }
            }
            s_tile_nib_mask[ti] = m;
            s_tile_nib_gen[ti] = rg;
        }
        mask |= s_tile_nib_mask[ti];
        if (mask == 0xFFFFu) break;
    }
    return mask;
}
static u32 s_global_gen;

static TexSlot s_ts[1][SLOTS_PER_HALF];
static PalEntry s_p4[1][PAL4_ENTRIES];
static PalEntry s_p8[1][PAL8_ENTRIES];
typedef struct { u8 cur_mask, prev_mask; u32 cur_frame, prev_frame; } PageHull;
static PageHull s_hull[2][32];
static u32 s_age;
static u32 s_frame = 1;
static int s_back;            /* half the frame being built uses */
static int s_back_lcd;        /* back half banks are mapped to LCD right now */
static int s_swap_pending;    /* a glFlush was issued and the swap may not have happened yet */
static volatile u32 s_hw_vb;
static u32 s_flush_vb;

static NdsTexStats s_st;
static u32 s_frame_tex_overflow, s_frame_pal_overflow;
#ifdef MML1_DEBUG_HUD
#define DBGC(x) x
#else
#define DBGC(x)
#endif
#ifdef MML1_DEBUG_HUD
u32 g_acc_to, g_acc_smax;
#ifdef MML1_AUTOPILOT
static char s_odump[12288];
#else
static char s_odump[4];
#endif
static u32 s_odump_len, s_odump_n;
void nds_tex_odump(const char *path) { FILE *f = fopen(path, "w"); if (f) { fwrite(s_odump, 1, s_odump_len, f); fclose(f); } }
u32 g_acc_p4max, g_acc_p8max, g_acc_p4o, g_acc_p8o;
u32 g_dbg_p4used, g_dbg_p8used, g_dbg_p4o, g_dbg_p8o, g_dbg_p4o_f, g_dbg_p8o_f;
#endif

/* framebuffer rectangles (draw areas of at least 256x200): never shadowed */
static u16 s_fb[2][4];
static int s_fb_n;
static u32 s_fb_drop;

/* LoadImage state */
static int s_ld_active;
static u16 s_ld_x, s_ld_y, s_ld_w, s_ld_h, s_ld_cx, s_ld_cy;
static u32 s_ld_idx, s_ld_total;

/* last bind */
static u32 s_lb_key = 0xFFFFFFFFu, s_lb_gen, s_lb_frame;
static int s_lb_voff, s_lb_semi;
static u32 s_lb_tex, s_lb_pal;

/* deferred flush (NDS_PACE_IRQ in gpu_nds.c): the frame's SWAP_BUFFERS is written from this IRQ on the cadence */
volatile int g_flush_deferred;
void (*g_vblank_hook)(void);
static void on_hw_vblank(void) {
    s_hw_vb++;
    if (g_vblank_hook) g_vblank_hook();
}
void ntex_flush_issued(void) { s_flush_vb = s_hw_vb; }

static inline u32 tile_index(u32 x, u32 y) {
    return ((y & 511u) >> 4) * TILES_X + ((x & 1023u) >> 6);
}

static inline u32 region_index(u32 x, u32 y) {
    return ((y & 511u) >> 8) * 16u + ((x & 1023u) >> 6);
}

static inline int in_fb(u32 x, u32 y) {
    int i;
    for (i = 0; i < s_fb_n; i++) {
        if (x >= s_fb[i][0] && x < s_fb[i][2] && y >= s_fb[i][1] && y < s_fb[i][3]) {
            return 1;
        }
    }
    return 0;
}

/* VRAM banks E (64 KiB) and I (16 KiB) in LCD mode are otherwise unused: the first 40 shadow tiles live there, so the
 * PS1 VRAM shadow costs that much less main RAM (16/32-bit accesses only, as everything here does). */
#define VTILE_E_BASE 0x06880000u
#define VTILE_I_BASE 0x068A0000u
#define VTILES_E 32u
#define VTILES 40u
static u8 s_vtile_used[VTILES];

static int is_vtile(const u16 *t) {
    uintptr_t a = (uintptr_t)t;
    return (a >= VTILE_E_BASE && a < VTILE_E_BASE + VTILES_E * TILE_HW * 2u) ||
           (a >= VTILE_I_BASE && a < VTILE_I_BASE + (VTILES - VTILES_E) * TILE_HW * 2u);
}

#ifndef NDS_VTILES
#define NDS_VTILES 1
#endif

static u16 *vtile_alloc(void) {
    u32 i;
    if (!NDS_VTILES) return NULL;
    for (i = 0; i < VTILES; i++) {
        if (!s_vtile_used[i]) {
            s_vtile_used[i] = 1;
            return (u16 *)(i < VTILES_E ? VTILE_E_BASE + i * TILE_HW * 2u
                                        : VTILE_I_BASE + (i - VTILES_E) * TILE_HW * 2u);
        }
    }
    return NULL;
}

static u16 *tile_alloc(u32 ti) {
    u16 *t = s_tile[ti];
    if (t == NULL) {
        t = vtile_alloc();
        if (t != NULL) {
            u32 *w = (u32 *)t, k;
            for (k = 0; k < TILE_HW / 2u; k++) w[k] = 0;
            s_tile[ti] = t;
            s_st.tiles_alloc++;
            return t;
        }
        t = (u16 *)malloc(TILE_HW * 2u);
        if (t == NULL) {
            s_st.tiles_failed++;
            return NULL;
        }
        memset(t, 0, TILE_HW * 2u);
        s_tile[ti] = t;
        s_st.tiles_alloc++;
    }
    return t;
}

static inline void bump_region(u32 r) {
    s_region_gen[r]++;
    s_global_gen++;
    s_st.region_mask |= 1u << r;
}

u16 ntex_read_pixel(u16 x, u16 y) {
    const u16 *t = s_tile[tile_index(x, y)];
    return t ? t[((y & 15u) << 6) | (x & 63u)] : 0u;
}

static inline void write_pixel(u32 x, u32 y, u16 px) {
    u32 ti;
    u16 *t;
    x &= 1023u;
    y &= 511u;
    if (s_fb_n && in_fb(x, y)) {
        s_fb_drop++;
        return;
    }
    ti = tile_index(x, y);
    t = s_tile[ti];
    if (t == NULL) {
        if (px == 0u) {
            return;
        }
        t = tile_alloc(ti);
        if (t == NULL) {
            return;
        }
    }
    t[((y & 15u) << 6) | (x & 63u)] = px;
}

/* ---- banks ---------------------------------------------------------------- */

static void map_half_tex(int half) {
    (void)half;
    vramSetBankA(VRAM_A_TEXTURE_SLOT0);
    vramSetBankB(VRAM_B_TEXTURE_SLOT1);
    vramSetBankC(VRAM_C_TEXTURE_SLOT2);
    vramSetBankD(VRAM_D_TEXTURE_SLOT3);
    vramSetBankF(VRAM_F_TEX_PALETTE_SLOT0);
}

static void map_half_lcd(int half) {
    (void)half;
    vramSetBankA(VRAM_A_LCD);
    vramSetBankB(VRAM_B_LCD);
    vramSetBankC(VRAM_C_LCD);
    vramSetBankD(VRAM_D_LCD);
    vramSetBankF(VRAM_F_LCD);
}

/* Uploads requested while the swap is still pending are queued and run once it has happened (at a later bind or
 * at the latest before the next flush), so building a frame never waits for the hardware vblank. */
typedef struct {
    u8 kind;      /* 0 page, 1 palette */
    u8 slot, cx, cy, tp, n, vh, remap;
    u16 clut;
    u32 off, ncolors;
} PendingUpload;

#define PENDING_MAX 256u
static PendingUpload s_pend[PENDING_MAX];
static u32 s_pend_n;

static void upload_page(int half, u32 slot, u8 cx, u8 cy, u8 tp, u8 n, u8 vh, u16 clut, u8 remap);
static void upload_pal(int half, u32 off, u16 clut, u32 ncolors);

static inline __attribute__((unused)) int swap_done(void) {
    return !s_swap_pending || (!g_flush_deferred && s_hw_vb != s_flush_vb && !(GFX_STATUS & (1u << 27)));
}

/* The back half may be written only once the 3D engine has stopped reading it: after the swap that followed the
 * last flush (the half was the shown one until then). */
static void ensure_back_lcd(void);


#define VRAM_STAGE_WORDS 8192u /* 32 KiB staging buffer for batched VBlank-safe LCD writes */
#define VRAM_OP_MAX 256u
typedef struct {
    u32 *dst;
    const u32 *src;
    u32 words;
} VramOp;
static u32 s_vram_stage[VRAM_STAGE_WORDS];
static VramOp s_vops[VRAM_OP_MAX];
static u32 s_vop_n;
static u32 s_stage_used;

static void vram_flush_ops(void) {
    u32 idx = 0;
    if (s_vop_n == 0u) {
        return;
    }
    while (idx < s_vop_n) {
        int ime = enterCriticalSection();
        u32 vc = REG_VCOUNT;
        if (vc >= 192u && vc < 211u) {
            map_half_lcd(0);
            while (idx < s_vop_n) {
                VramOp *op = &s_vops[idx];
                if (op->src) {
                    memcpy(op->dst, op->src, op->words * 4u);
                } else {
                    memset(op->dst, 0, op->words * 4u);
                }
                idx++;
                if (REG_VCOUNT >= 211u) {
                    break;
                }
            }
            map_half_tex(0);
            leaveCriticalSection(ime);
            continue;
        }
        leaveCriticalSection(ime);
        s_st.swap_waits++;
        swiWaitForVBlank();
    }
    s_vop_n = 0;
    s_stage_used = 0;
}

static u32 *vram_stage_alloc(u32 words) {
    if (s_vop_n >= VRAM_OP_MAX || s_stage_used + words > VRAM_STAGE_WORDS) {
        vram_flush_ops();
    }
    u32 *p = s_vram_stage + s_stage_used;
    s_stage_used += words;
    return p;
}

static void vram_queue_op(u32 *dst, const u32 *src, u32 words) {
    if (words == 0u) {
        return;
    }
    if (s_vop_n >= VRAM_OP_MAX) {
        vram_flush_ops();
    }
    s_vops[s_vop_n].dst = dst;
    s_vops[s_vop_n].src = src;
    s_vops[s_vop_n].words = words;
    s_vop_n++;
}

static void run_pending(void) {
    u32 i;
    if (s_pend_n == 0u) {
        return;
    }
    for (i = 0; i < s_pend_n; i++) {
        PendingUpload *p = &s_pend[i];
        if (p->kind == 0u) {
            upload_page(0, p->slot, p->cx, p->cy, p->tp, p->n, p->vh, p->clut, p->remap);
        } else {
            upload_pal(0, p->off, p->clut, p->ncolors);
        }
    }
    vram_flush_ops();
    s_pend_n = 0;
}

static void queue_page(u32 slot, u8 cx, u8 cy, u8 tp, u8 n, u8 vh, u16 clut, u8 remap) {
    if (s_pend_n >= PENDING_MAX) {
        run_pending();
    }
    s_pend[s_pend_n].kind = 0;
    s_pend[s_pend_n].slot = (u8)slot;
    s_pend[s_pend_n].cx = cx;
    s_pend[s_pend_n].cy = cy;
    s_pend[s_pend_n].tp = tp;
    s_pend[s_pend_n].n = n;
    s_pend[s_pend_n].vh = vh;
    s_pend[s_pend_n].remap = remap;
    s_pend[s_pend_n].clut = clut;
    s_pend_n++;
}

static void queue_pal(u32 off, u16 clut, u32 ncolors) {
    if (s_pend_n >= PENDING_MAX) {
        run_pending();
    }
    s_pend[s_pend_n].kind = 1;
    s_pend[s_pend_n].off = off;
    s_pend[s_pend_n].clut = clut;
    s_pend[s_pend_n].ncolors = ncolors;
    s_pend_n++;
}

static __attribute__((unused)) void ensure_back_lcd(void) {
    if (s_back_lcd) {
        return;
    }
    if (s_swap_pending) {
        if (g_flush_deferred) {
            s_st.swap_waits++;
            while (g_flush_deferred) swiWaitForVBlank();
        }
        if (s_hw_vb == s_flush_vb || (GFX_STATUS & (1u << 27))) {
            s_st.swap_waits++;
            while (s_hw_vb == s_flush_vb) {
                swiWaitForVBlank();
            }
            while (GFX_STATUS & (1u << 27)) {
            }
        }
        s_swap_pending = 0;
    }
    map_half_lcd(s_back);
    s_back_lcd = 1;
}

static inline u32 *slot_lcd(int half, u32 slot) {
    return (u32 *)(LCD_TEX_BASE + ((u32)half * SLOTS_PER_HALF + slot) * SLOT_BYTES);
}

static inline u16 *pal_lcd(int half, u32 off) {
    return (u16 *)(LCD_PAL_BASE + (u32)half * PAL_HALF_BYTES + off);
}

/* ---- init / reset ---------------------------------------------------------- */

void ntex_reset(void) {
    u32 i;
    memset(s_ts, 0, sizeof(s_ts));
    memset(s_p4, 0, sizeof(s_p4));
    memset(s_p8, 0, sizeof(s_p8));
    memset(s_hull, 0, sizeof(s_hull));
    memset(s_tile_nib_gen, 0, sizeof(s_tile_nib_gen));
    for (i = 0; i < REGIONS; i++) {
        s_region_gen[i]++;
    }
    s_global_gen++;
    s_lb_key = 0xFFFFFFFFu;
    s_ld_active = 0;
}

void ntex_init(void) {
    u32 i;
    irqSet(IRQ_VBLANK, on_hw_vblank);
    irqEnable(IRQ_VBLANK);
    for (i = 0; i < TILES_X * TILES_Y; i++) {
        if (s_tile[i] != NULL) {
            if (!is_vtile(s_tile[i])) free(s_tile[i]);
            s_tile[i] = NULL;
        }
    }
    memset(s_vtile_used, 0, sizeof(s_vtile_used));
    memset(&s_st, 0, sizeof(s_st));
    map_half_lcd(0);
    map_half_lcd(1);
    memset((void *)LCD_TEX_BASE, 0, 4u * 128u * 1024u);
    memset((void *)LCD_PAL_BASE, 0, 2u * PAL_HALF_BYTES);
    map_half_tex(0);
    map_half_tex(1);
    vramSetBankE(VRAM_E_LCD); /* shadow tiles (tile_alloc) */
    vramSetBankI(VRAM_I_LCD);
    s_back = 0;
    s_back_lcd = 0;
    s_swap_pending = 0;
    s_fb_n = 0;
    ntex_reset();
}

void ntex_note_draw_area(u16 x0, u16 y0, u16 x1, u16 y1) {
    int i;
    if (x1 < x0 || y1 < y0 || (u32)(x1 - x0 + 1u) < 256u || (u32)(y1 - y0 + 1u) < 200u) {
        return;
    }
    for (i = 0; i < s_fb_n; i++) {
        if (s_fb[i][0] == x0 && s_fb[i][1] == y0) {
            s_fb[i][2] = (u16)(x1 + 1u);
            s_fb[i][3] = (u16)(y1 + 1u);
            return;
        }
    }
    if (s_fb_n < 2) {
        i = s_fb_n++;
    } else {
        s_fb[0][0] = s_fb[1][0];
        s_fb[0][1] = s_fb[1][1];
        s_fb[0][2] = s_fb[1][2];
        s_fb[0][3] = s_fb[1][3];
        i = 1;
    }
    s_fb[i][0] = x0;
    s_fb[i][1] = y0;
    s_fb[i][2] = (u16)(x1 + 1u);
    s_fb[i][3] = (u16)(y1 + 1u);
}

/* ---- transfers -------------------------------------------------------------- */

void ntex_load_begin(u16 x, u16 y, u16 w, u16 h) {
    s_ld_x = x;
    s_ld_y = y;
    s_ld_w = w;
    s_ld_h = h;
    s_ld_cx = 0;
    s_ld_cy = 0;
    s_ld_idx = 0;
    s_ld_total = (u32)w * (u32)h;
    s_ld_active = s_ld_total != 0u;
    s_st.load_images++;
}

int ntex_load_active(void) {
    return s_ld_active;
}

void ntex_load_cancel(void) {
    s_ld_active = 0;
}

u32 ntex_load_feed(const u32 *words, u32 max_words) {
    /* span-wise: a span is the rest of the current image row inside one 64-pixel tile row */
    const u16 *src = (const u16 *)words;
    u32 avail = max_words * 2u;
    u32 hw = 0;
    u32 regions = 0;

    while (hw < avail && s_ld_idx < s_ld_total) {
        u32 x = (u32)(s_ld_x + s_ld_cx) & 1023u;
        u32 y = (u32)(s_ld_y + s_ld_cy) & 511u;
        u32 span = 64u - (x & 63u);
        u32 k;
        if (span > (u32)(s_ld_w - s_ld_cx)) span = (u32)(s_ld_w - s_ld_cx);
        if (span > avail - hw) span = avail - hw;
        if (span > s_ld_total - s_ld_idx) span = s_ld_total - s_ld_idx;

        if (s_fb_n && in_fb(x, y)) {
            s_fb_drop += span;
        } else {
            u32 ti = tile_index(x, y);
            u16 *t = s_tile[ti];
            if (t == NULL) {
                for (k = 0; k < span; k++) {
                    if (src[hw + k] != 0u) {
                        t = tile_alloc(ti);
                        break;
                    }
                }
            }
            if (t != NULL) {
                /* copy and compare: a reload of identical texels (the game re-sends its CLUTs every frame) does not
                 * bump the region, so nothing that samples it is re-uploaded or rebound */
                u16 *d = t + (((y & 15u) << 6) | (x & 63u));
                const u16 *sp = src + hw;
                u32 diff = 0;
                k = 0;
                if ((((uintptr_t)d | (uintptr_t)sp) & 3u) == 0u) {
                    u32 *d32 = (u32 *)d;
                    const u32 *s32 = (const u32 *)sp;
                    u32 n32 = span >> 1, i;
                    for (i = 0; i < n32; i++) {
                        u32 nv = s32[i];
                        diff |= d32[i] ^ nv;
                        d32[i] = nv;
                    }
                    k = n32 << 1;
                }
                for (; k < span; k++) {
                    diff |= (u32)(d[k] ^ sp[k]);
                    d[k] = sp[k];
                }
                if (diff) regions |= 1u << region_index(x, y);
            }
        }
        hw += span;
        s_ld_idx += span;
        s_ld_cx = (u16)(s_ld_cx + span);
        if (s_ld_cx >= s_ld_w) {
            s_ld_cx = 0;
            s_ld_cy++;
        }
    }
    while (regions) {
        u32 r = (u32)__builtin_ctz(regions);
        regions &= regions - 1u;
        bump_region(r);
    }
    if (s_ld_idx >= s_ld_total) {
        s_ld_active = 0;
    }
    return (hw + 1u) >> 1;
}

static void bump_rect(u16 x0, u16 y0, u16 w, u16 h) {
    u32 i, j;
    for (j = 0; j < h;) {
        u32 y = (u32)(y0 + j) & 511u;
        for (i = 0; i < w;) {
            u32 x = (u32)(x0 + i) & 1023u;
            bump_region(region_index(x, y));
            i += 64u - (x & 63u);
        }
        j += 256u - (y & 255u);
    }
}

void ntex_move(u16 sx, u16 sy, u16 dx, u16 dy, u16 w, u16 h) {
    u32 i, j;
    s_st.move_images++;
    for (j = 0; j < h; j++) {
        for (i = 0; i < w; i++) {
            write_pixel(dx + i, dy + j, ntex_read_pixel((u16)((sx + i) & 1023u), (u16)((sy + j) & 511u)));
        }
    }
    bump_rect(dx, dy, w, h);
}

void ntex_fill(u16 x, u16 y, u16 w, u16 h, u16 color15) {
    if (w == 0u || h == 0u) return;
    /* O(1) skip when the entire fill rect lies inside a registered framebuffer draw area */
    for (int f = 0; f < s_fb_n; f++) {
        if (x >= s_fb[f][0] && (u32)x + w <= s_fb[f][2] &&
            y >= s_fb[f][1] && (u32)y + h <= s_fb[f][3]) {
            s_fb_drop += (u32)w * (u32)h;
            return;
        }
    }
    for (u32 j = 0; j < h; j++) {
        u32 py = ((u32)y + j) & 511u;
        u32 i = 0;
        while (i < w) {
            u32 px = ((u32)x + i) & 1023u;
            u32 span = 64u - (px & 63u);
            if (span > (u32)w - i) span = (u32)w - i;
            if (s_fb_n && in_fb(px, py)) {
                s_fb_drop += span;
            } else {
                u32 ti = tile_index(px, py);
                u16 *t = s_tile[ti];
                if (t == NULL) {
                    if (color15 != 0u) t = tile_alloc(ti);
                }
                if (t != NULL) {
                    u16 *dst = &t[((py & 15u) << 6) | (px & 63u)];
                    if (color15 == 0u) {
                        memset(dst, 0, span * sizeof(u16));
                    } else {
                        for (u32 k = 0; k < span; k++) dst[k] = color15;
                    }
                }
            }
            i += span;
        }
    }
    bump_rect(x, y, w, h);
}

/* ---- texture slots ----------------------------------------------------------- */

static u32 page_gen(u8 cx, u8 cy, u8 n) {
    u32 g = 0, k;
    for (k = 0; k < n; k++) {
        g += s_region_gen[(u32)cy * 16u + ((cx + k) & 15u)];
    }
    return g;
}

/* PS1 texture window (GP0 E2): the texels of the window rectangle, w x h with w = 8 << (n >> 5), h = 8 << (vh >> 5), from
 * page texel (8 * (n & 31), 8 * (vh & 31)), as a small texture the DS repeats in s and t like the PS1 wraps u and v. */
static void upload_window(int half, u32 slot, u8 cx, u8 cy, u8 tp, u8 n, u8 vh) {
    u32 *dst = slot_lcd(half, slot);
    const u32 w = 8u << (n >> 5), h = 8u << (vh >> 5), ox = (u32)(n & 31u) * 8u, oy = (u32)(vh & 31u) * 8u;
    const u32 bx = (u32)cx * 64u, by = (u32)cy * 256u;
    const u32 row_hw = tp == 4u ? (w >> 2) : tp == 5u ? (w >> 1) : w;
    u32 x, y;
    for (y = 0; y < h; y++) {
        u32 wwords = (row_hw + 1u) >> 1;
        u32 *st = vram_stage_alloc(wwords);
        u16 *d = (u16 *)st;
        const u16 vy = (u16)((by + ((oy + y) & 255u)) & 511u);
        if (tp == 4u) {
            for (x = 0; x < w; x += 4u) {
                u32 q = 0, k;
                for (k = 0; k < 4u; k++) {
                    u32 u = (ox + x + k) & 255u;
                    u16 wd = ntex_read_pixel((u16)((bx + (u >> 2)) & 1023u), vy);
                    q |= (u32)((wd >> ((u & 3u) * 4u)) & 15u) << (k * 4u);
                }
                *d++ = (u16)q;
            }
        } else if (tp == 5u) {
            for (x = 0; x < w; x += 2u) {
                u32 q = 0, k;
                for (k = 0; k < 2u; k++) {
                    u32 u = (ox + x + k) & 255u;
                    u16 wd = ntex_read_pixel((u16)((bx + (u >> 1)) & 1023u), vy);
                    q |= (u32)((wd >> ((u & 1u) * 8u)) & 255u) << (k * 8u);
                }
                *d++ = (u16)q;
            }
        } else {
            for (x = 0; x < w; x++) {
                u16 c = ntex_read_pixel((u16)((bx + ((ox + x) & 255u)) & 1023u), vy);
                *d++ = c ? (u16)(c | 0x8000u) : 0u;
            }
        }
        vram_queue_op(dst + y * (row_hw >> 1), st, wwords);
    }
    s_st.tex_uploads++;
    s_st.tex_upload_bytes += w * h * (tp == 4u ? 1u : tp == 5u ? 2u : 4u) / 2u;
}

static void build_zero_remap(u16 clut, u32 ncolors, u8 *map) {
    u32 x = (u32)(clut & 0x3Fu) << 4, y = (u32)(clut >> 6) & 0x1FFu;
    u32 i, firstz = 0;
    u16 c0 = ntex_read_pixel((u16)x, (u16)y);
    for (i = 0; i < ncolors; i++) {
        u16 col = ntex_read_pixel((u16)((x + i) & 1023u), (u16)y);
        if (col == 0u) {
            if (i > 0u && firstz == 0u) firstz = i;
            map[i] = 0u;
        } else {
            map[i] = (u8)i;
        }
    }
    if (c0 != 0u && firstz != 0u) {
        map[0] = (u8)firstz;
    }
}

static void build_zero_remap_mask16(u16 zmask, u8 *map) {
    u32 i, firstz = 0;
    for (i = 0; i < 16u; i++) {
        if (zmask & (1u << i)) {
            if (i > 0u && firstz == 0u) firstz = i;
            map[i] = 0u;
        } else {
            map[i] = (u8)i;
        }
    }
    if (!(zmask & 1u) && firstz != 0u) {
        map[0] = (u8)firstz;
    }
}

static void upload_page(int half, u32 slot, u8 cx, u8 cy, u8 tp, u8 n, u8 vh, u16 clut, u8 remap) {
    u32 *dst = slot_lcd(half, slot);
    if (tp >= 4u) {
        upload_window(half, slot, cx, cy, tp, n, vh);
        return;
    }
    u32 band, r, k;
    const u32 r0 = (u32)(vh >> 3) * BAND_ROWS, r1 = ((u32)(vh & 7u) + 1u) * BAND_ROWS;
    u32 bytes = (r1 - r0) * (tp == 0u ? 128u : tp == 3u ? 256u : 128u * n);

    if (tp == 3u) {
        /* A3I5 from a 4bpp page: index in bits 0-4, alpha (bits 5-7) from the CLUT colour's brightness, so an additive
         * PS1 blend (B + F) becomes a blend that shows bright texels and lets dark ones through */
        u8 amap[16];
        u16 x0 = (u16)((u32)(clut & 0x3Fu) << 4), y0 = (u16)((clut >> 6) & 0x1FFu);
        u8 *d8 = (u8 *)dst;
        for (k = 0; k < 16u; k++) {
            u16 c = ntex_read_pixel((u16)((x0 + k) & 1023u), y0);
            u32 mx = c & 31u, g5 = (c >> 5) & 31u, b5 = (c >> 10) & 31u;
            if (g5 > mx) mx = g5;
            if (b5 > mx) mx = b5;
            amap[k] = (u8)((((mx * 7u + 7u) / 31u) << 5) | k);
        }
        (void)d8;
        for (u32 rb = r0; rb < r1; rb += 8u) {
            u32 r_end = rb + 8u < r1 ? rb + 8u : r1;
            u32 wwords = (r_end - rb) * 64u;
            u32 *st = vram_stage_alloc(wwords);
            u16 *st16 = (u16 *)st;
            for (r = rb; r < r_end; r++) {
                const u16 *t = s_tile[((u32)cy * 16u + (r >> 4)) * TILES_X + cx];
                u16 *dd = st16 + (r - rb) * 128u;
                if (t) {
                    t += (r & 15u) * 64u;
                    for (k = 0; k < 64u; k++) {
                        u16 w = t[k];
                        dd[2u * k]      = (u16)(amap[w & 15u] | ((u16)amap[(w >> 4) & 15u] << 8));
                        dd[2u * k + 1u] = (u16)(amap[(w >> 8) & 15u] | ((u16)amap[w >> 12] << 8));
                    }
                } else {
                    for (k = 0; k < 128u; k++) dd[k] = 0;
                }
            }
            vram_queue_op(dst + (rb - r0) * 64u, st, wwords);
        }
    } else if (tp == 0u) {
        /* 4bpp: 256 texels = 64 halfwords a row, one region; a tile is 16 whole rows (512 words = 2 KiB) */
        if (!remap) {
            for (band = r0 >> 4; band < (r1 >> 4); band++) {
                const u32 *t = (const u32 *)s_tile[((u32)cy * 16u + band) * TILES_X + cx];
                u32 *d = dst + (band - (r0 >> 4)) * (TILE_HW / 2u);
                vram_queue_op(d, t, TILE_HW / 2u);
            }
        } else {
            u8 map[16];
            build_zero_remap_mask16(clut, map);
            for (band = r0 >> 4; band < (r1 >> 4); band++) {
                const u32 *t = (const u32 *)s_tile[((u32)cy * 16u + band) * TILES_X + cx];
                u32 *d = dst + (band - (r0 >> 4)) * (TILE_HW / 2u);
                if (t) {
                    u32 *st = vram_stage_alloc(TILE_HW / 2u);
                    for (k = 0; k < TILE_HW / 2u; k++) {
                        u32 w = t[k];
                        st[k] = (u32)map[w & 15u] | ((u32)map[(w >> 4) & 15u] << 4) |
                                ((u32)map[(w >> 8) & 15u] << 8) | ((u32)map[(w >> 12) & 15u] << 12) |
                                ((u32)map[(w >> 16) & 15u] << 16) | ((u32)map[(w >> 20) & 15u] << 20) |
                                ((u32)map[(w >> 24) & 15u] << 24) | ((u32)map[w >> 28] << 28);
                    }
                    vram_queue_op(d, st, TILE_HW / 2u);
                } else {
                    vram_queue_op(d, NULL, TILE_HW / 2u);
                }
            }
        }
    } else if (tp == 1u) {
        u8 map[256];
        if (remap) build_zero_remap(clut, 256u, map);
        u32 row_w = 32u * n;
        u32 batch = 512u / row_w;
        for (u32 rb = r0; rb < r1; rb += batch) {
            u32 r_end = rb + batch < r1 ? rb + batch : r1;
            u32 wwords = (r_end - rb) * row_w;
            u32 *st = vram_stage_alloc(wwords);
            for (r = rb; r < r_end; r++) {
                u32 *d = st + (r - rb) * row_w;
                for (k = 0; k < n; k++) {
                    const u32 *t = (const u32 *)s_tile[((u32)cy * 16u + (r >> 4)) * TILES_X + ((cx + k) & 15u)];
                    u32 *dd = d + k * 32u;
                    u32 m;
                    if (t) {
                        t += (r & 15u) * 32u;
                        if (!remap) {
                            for (m = 0; m < 32u; m++) dd[m] = t[m];
                        } else {
                            for (m = 0; m < 32u; m++) {
                                u32 w = t[m];
                                dd[m] = (u32)map[w & 0xFFu] | ((u32)map[(w >> 8) & 0xFFu] << 8) |
                                        ((u32)map[(w >> 16) & 0xFFu] << 16) | ((u32)map[w >> 24] << 24);
                            }
                        }
                    } else {
                        for (m = 0; m < 32u; m++) dd[m] = 0;
                    }
                }
            }
            vram_queue_op(dst + (rb - r0) * row_w, st, wwords);
        }
    } else {
        u32 row_w = 32u * n;
        u32 batch = 512u / row_w;
        for (u32 rb = r0; rb < r1; rb += batch) {
            u32 r_end = rb + batch < r1 ? rb + batch : r1;
            u32 wwords = (r_end - rb) * row_w;
            u32 *st = vram_stage_alloc(wwords);
            for (r = rb; r < r_end; r++) {
                u16 *d16 = (u16 *)(st + (r - rb) * row_w);
                for (k = 0; k < n; k++) {
                    const u16 *t = s_tile[((u32)cy * 16u + (r >> 4)) * TILES_X + ((cx + k) & 15u)];
                    u16 *dd = d16 + k * 64u;
                    u32 m;
                    if (t) {
                        t += (r & 15u) * 64u;
                        for (m = 0; m < 64u; m++) {
                            u16 px = t[m];
                            dd[m] = px ? (u16)(px | 0x8000u) : 0u;
                        }
                    } else {
                        for (m = 0; m < 64u; m++) dd[m] = 0;
                    }
                }
            }
            vram_queue_op(dst + (rb - r0) * row_w, st, wwords);
        }
    }
    s_st.tex_uploads++;
    s_st.tex_upload_bytes += bytes;
}

#ifndef NDS_TEX_RESERVE
#define NDS_TEX_RESERVE 0
#endif
static u32 clut_gen(u16 clut, u32 ncolors);
static u32 s_last_over_frame = 0x80000000u;

static inline void hull_record(u8 cx, u8 cy, u8 tp, u8 vh_orig) {
    PageHull *h = &s_hull[tp][(u32)cy * 16u + cx];
    u32 lo = (u32)(vh_orig >> 3), hi = (u32)(vh_orig & 7u);
    u8 bits = (u8)(((2u << hi) - (1u << lo)) & 0xFFu);
    if (h->cur_frame != s_frame) {
        h->prev_mask = h->cur_mask;
        h->prev_frame = h->cur_frame;
        h->cur_mask = bits;
        h->cur_frame = s_frame;
    } else {
        h->cur_mask |= bits;
    }
}

static inline void mask_cluster(u8 mask, u32 req_lo, u32 req_hi, u32 *out_lo, u32 *out_hi) {
    u32 lo = req_lo, hi = req_hi;
    while (lo > 0u) {
        if (mask & (1u << (lo - 1u))) { lo--; }
        else if (lo >= 2u && (mask & (1u << (lo - 2u)))) { lo -= 2u; }
        else break;
    }
    while (hi < 7u) {
        if (mask & (1u << (hi + 1u))) { hi++; }
        else if (hi <= 5u && (mask & (1u << (hi + 2u)))) { hi += 2u; }
        else break;
    }
    *out_lo = lo;
    *out_hi = hi;
}

static inline u8 hull_recent_mask(u8 cx, u8 cy, u8 tp) {
    const PageHull *h = &s_hull[tp][(u32)cy * 16u + cx];
    u8 m = 0;
    if (h->cur_frame != 0u && s_frame - h->cur_frame <= 4u) m |= h->cur_mask;
    if (h->prev_frame != 0u && s_frame - h->prev_frame <= 4u) m |= h->prev_mask;
    return m;
}

static void preframe_defrag(void) {
    TexSlot *ts = s_ts[s_back];
    u32 i;
    for (i = 0; i < SLOTS_PER_HALF; i++) {
        TexSlot *e = &ts[i];
        if (!e->valid || !e->head) continue;
        if (s_frame - e->frame > 60u) {
            u32 k, n = e->nslots;
            for (k = i; k < i + n && k < SLOTS_PER_HALF; k++) {
                ts[k].valid = 0;
                ts[k].head = 0;
            }
            continue;
        }
        if (e->tp < 2u && (s_frame - e->frame >= 2u)) {
            u8 m = hull_recent_mask(e->cx, e->cy, e->tp);
            u32 elo = (u32)(e->vh >> 3), ehi = (u32)(e->vh & 7u);
            u32 clo = elo, chi = ehi;
            int drop = 0;
            if (m) {
                mask_cluster(m, elo, ehi, &clo, &chi);
                if (clo < elo || chi > ehi) drop = 1;
            }
            if (!drop) {
                u32 j;
                for (j = 0; j < SLOTS_PER_HALF; j++) {
                    TexSlot *o = &ts[j];
                    if (j == i || !o->valid || !o->head) continue;
                    if (o->cx == e->cx && o->cy == e->cy && o->tp == e->tp && o->nw == e->nw && o->remap == e->remap && (!e->remap || o->clut == e->clut)) {
                        u32 olo = (u32)(o->vh >> 3), ohi = (u32)(o->vh & 7u);
                        if (olo <= ehi && ohi >= elo) { drop = 1; break; }
                    }
                }
            }
            if (drop) {
                u32 k, n = e->nslots;
                for (k = i; k < i + n && k < SLOTS_PER_HALF; k++) {
                    ts[k].valid = 0;
                    ts[k].head = 0;
                }
            }
        }
    }
    {
        u32 total_free = 0, run = 0, max_run = 0;
        for (i = 0; i < SLOTS_PER_HALF; i++) {
            if (!ts[i].valid) {
                total_free++;
                run++;
                if (run > max_run) max_run = run;
            } else {
                run = 0;
            }
        }
        if (s_frame - s_last_over_frame <= 2u && max_run < 8u) {
            memset(ts, 0, sizeof(s_ts[0]));
        }
    }
}

#define TEX_RESERVE 2u
static int s_tex_prio;
void ntex_set_prio(int prio) { s_tex_prio = prio; }
static __attribute__((noinline)) int reserve_blocks(u32 units) {
    const TexSlot *ts = s_ts[s_back];
    u32 i, freeu = 0;
    for (i = 0; i < SLOTS_PER_HALF; i++) {
        if (!ts[i].valid || ts[ts[i].owner].frame != s_frame) freeu++;
    }
    return freeu < units + TEX_RESERVE;
}

static u32 alloc_units(u32 units, u8 cx, u8 cy, u8 tp, u8 nw, u8 vh, u16 clut, u8 remap, u32 gen) {
    TexSlot *ts = s_ts[s_back];
    u32 i, best = 0xFFFFFFFFu, best_rec = 2u, best_rlen = 0xFFFFFFFFu, best_age = 0xFFFFFFFFu;
    if (NDS_TEX_RESERVE && !s_tex_prio && s_frame - s_last_over_frame < 120u && reserve_blocks(units)) {
        s_frame_tex_overflow++;
        return 0xFFFFFFFEu;
    }
    i = 0;
    while (i < SLOTS_PER_HALF) {
        u32 rstart, rlen, pass;
        if (ts[i].valid && (s_frame - ts[ts[i].owner].frame <= 1u)) {
            i++;
            continue;
        }
        rstart = i;
        while (i < SLOTS_PER_HALF && !(ts[i].valid && (s_frame - ts[ts[i].owner].frame <= 1u))) {
            i++;
        }
        rlen = i - rstart;
        if (rlen < units) continue;
        for (pass = 0; pass < 2u; pass++) {
            u32 pos = (pass == 0u) ? rstart : (i - units);
            u32 k, rec = 0u, age = 0u;
            if (pass == 1u && pos == rstart) break;
            for (k = 0; k < units; k++) {
                if (ts[pos + k].valid) {
                    const TexSlot *e = &ts[ts[pos + k].owner];
                    if (s_frame - e->frame <= 2u) rec = 1u;
                    if (e->age > age) age = e->age;
                }
            }
            if (rec < best_rec ||
                (rec == best_rec && rlen < best_rlen) ||
                (rec == best_rec && rlen == best_rlen && age < best_age)) {
                best_rec = rec;
                best_rlen = rlen;
                best_age = age;
                best = pos;
            }
        }
    }
    if (best == 0xFFFFFFFFu) {
        s_frame_tex_overflow++;
        return best;
    }
    for (i = best; i < best + units; i++) {
        if (ts[i].valid) {
            u32 o = ts[i].owner, k;
            u32 on = ts[o].nslots;
            for (k = o; k < o + on && k < SLOTS_PER_HALF; k++) {
                ts[k].valid = 0;
                ts[k].head = 0;
            }
        }
    }
    for (i = best; i < best + units; i++) {
        ts[i].valid = 1;
        ts[i].head = (u8)(i == best);
        ts[i].owner = (u8)best;
    }
    ts[best].cx = cx;
    ts[best].cy = cy;
    ts[best].tp = tp;
    ts[best].nslots = (u8)units;
    ts[best].nw = nw;
    ts[best].vh = vh;
    ts[best].remap = remap;
    ts[best].clut = clut;
    ts[best].gen = gen;
    ts[best].age = ++s_age;
    ts[best].frame = s_frame;
    queue_page(best, cx, cy, tp, nw, vh, clut, remap);
    return best;
}

static int get_window(u8 cx, u8 cy, u8 tp, u8 n, u8 vh) {
    TexSlot *ts = s_ts[s_back];
    const u32 bytes = (8u << (n >> 5)) * (8u << (vh >> 5)) * (tp == 4u ? 1u : tp == 5u ? 2u : 4u) / 2u;
    const u32 units = (bytes + SLOT_BYTES - 1u) / SLOT_BYTES;
    const u32 gen = page_gen(cx, cy, tp == 4u ? 1u : tp == 5u ? 2u : 4u);
    u32 i;
    if (units > SLOTS_PER_HALF / 4u) return -2;
    for (i = 0; i < SLOTS_PER_HALF; i++) {
        TexSlot *e = &ts[i];
        if (e->valid && e->head && e->cx == cx && e->cy == cy && e->tp == tp && e->nw == n && e->vh == vh) {
            if (e->gen != gen) {
                queue_page(i, cx, cy, tp, n, vh, 0, 0);
                e->gen = gen;
            }
            e->age = ++s_age;
            e->frame = s_frame;
            return (int)i;
        }
    }
    i = alloc_units(units, cx, cy, tp, n, vh, 0, 0, gen);
    return i >= 0xFFFFFFFEu ? -1 : (int)i;
}

static int get_page(u8 cx, u8 cy, u8 tp, u8 n, u8 vh, u8 vh_orig, u16 clut, u8 remap, u8 *got_vh) {
    TexSlot *ts = s_ts[s_back];
    const u8 nw = n;
    const u32 rows_units = tp == 0u ? 1u : tp == 3u ? 2u : (u32)n;
    u32 units;
    u32 gen = (tp == 3u) ? (page_gen(cx, cy, 1u) + clut_gen(clut, 16u) * 7u)
            : (remap && tp == 1u) ? (page_gen(cx, cy, n) + clut_gen(clut, 256u) * 7u)
                         : page_gen(cx, cy, n);
    u32 i, best, hit = 0xFFFFFFFFu, hit_units = 0;
    u32 lo = (u32)(vh_orig >> 3), hi = (u32)(vh_orig & 7u);
    int has_live_overlap = 0;

    if (tp < 2u) {
        u8 m = hull_recent_mask(cx, cy, tp);
        if (m) mask_cluster(m, lo, hi, &lo, &hi);
    } else {
        lo = (u32)(vh >> 3);
        hi = (u32)(vh & 7u);
    }

    for (i = 0; i < SLOTS_PER_HALF; i++) {
        TexSlot *e = &ts[i];
        if (!e->valid || !e->head || e->cx != cx || e->cy != cy || e->tp != tp || e->remap != remap) {
            continue;
        }
        if ((tp == 3u || remap) && e->clut != clut) {
            continue;
        }
        if (e->nw == nw && (e->vh >> 3) <= (vh_orig >> 3) && (e->vh & 7u) >= (vh_orig & 7u)) {
            if (hit == 0xFFFFFFFFu || e->nslots > hit_units) {
                hit = i;
                hit_units = e->nslots;
            }
        }
        if (e->nw == nw && e->frame == s_frame) {
            u32 elo = (u32)(e->vh >> 3), ehi = (u32)(e->vh & 7u);
            if (elo <= hi && ehi >= lo) has_live_overlap = 1;
        }
    }
    if (has_live_overlap) {
        lo = (u32)(vh_orig >> 3);
        hi = (u32)(vh_orig & 7u);
    }
    if (hit != 0xFFFFFFFFu) {
        TexSlot *e = &ts[hit];
        if (e->gen != gen) {
            queue_page(hit, cx, cy, tp, e->nw, e->vh, clut, remap);
            e->gen = gen;
        }
        e->age = ++s_age;
        e->frame = s_frame;
        *got_vh = e->vh;
        return (int)hit;
    }
    {
        vh = (u8)((lo << 3) | hi);
        units = rows_units * (hi - lo + 1u);
        best = alloc_units(units, cx, cy, tp, nw, vh, clut, remap, gen);
        if (best >= 0xFFFFFFFEu && vh != vh_orig) {
            s_frame_tex_overflow--;
            vh = vh_orig;
            units = rows_units * ((u32)(vh_orig & 7u) - (u32)(vh_orig >> 3) + 1u);
            best = alloc_units(units, cx, cy, tp, nw, vh, clut, remap, gen);
        }
    }
    if (best >= 0xFFFFFFFEu) {
        if (best == 0xFFFFFFFFu) s_last_over_frame = s_frame;
        return -1;
    }
    *got_vh = vh;
    return (int)best;
}

static u32 clut_gen(u16 clut, u32 ncolors) {
    u32 x = (u32)(clut & 0x3Fu) << 4;
    u32 y = (u32)(clut >> 6) & 0x1FFu;
    u32 g = 0, i = 0;
    while (i < ncolors) {
        u32 px = (x + i) & 1023u;
        g = g * 3u + s_region_gen[region_index(px, y)];
        i += 64u - (px & 63u);
    }
    return g;
}

/* bit 0: entry 0 is 0x0000 (index 0 transparent). bit 1: the polygon's semi-transparency shows: on the PS1 it applies
 * only to texels with bit 15 set, so a CLUT with no such entry draws opaque even on a semi-transparent primitive; with
 * both kinds the more common one decides (the DS has one alpha per polygon). */
/* bit 0: has any 0x0000 transparent entry (index 0 transparent on DS).
 * bit 1: semi-transparent texels (STP bit 15) predominate.
 * bit 2: has a 0x0000 entry at index > 0 -> remap all 0x0000 indices to 0 and swap old index 0 to firstz. */
static u8 clut_flags(u16 clut, u32 ncolors, u16 *out_zmask) {
    u16 x = (u16)((u32)(clut & 0x3Fu) << 4), y = (u16)((clut >> 6) & 0x1FFu);
    u32 i, stp = 0, opaque = 0;
    u16 c0 = ntex_read_pixel(x, y), zm = 0;
    u8 f = (c0 == 0u) ? 1u : 0u;
    for (i = 0; i < ncolors; i++) {
        u16 c = ntex_read_pixel((u16)((x + i) & 1023u), y);
        if (c == 0u) {
            if (i < 16u) zm |= (u16)(1u << i);
            if (i > 0u) f |= (1u | 4u);
        } else if (c & 0x8000u) {
            stp++;
        } else {
            opaque++;
        }
    }
    if (stp != 0u && stp * 2u >= opaque) f |= 2u;
    if (out_zmask) *out_zmask = zm;
    return f;
}

static void upload_pal(int half, u32 off, u16 clut, u32 ncolors) {
    u32 x = (u32)(clut & 0x3Fu) << 4;
    u32 y = (u32)(clut >> 6) & 0x1FFu;
    u32 *st = vram_stage_alloc(ncolors >> 1);
    u16 *d = (u16 *)st;
    u32 i, firstz = 0;
    u16 c0 = ntex_read_pixel((u16)x, (u16)y);
    for (i = 0; i < ncolors; i++) {
        u16 col = ntex_read_pixel((u16)((x + i) & 1023u), (u16)y);
        if (i > 0u && col == 0u && firstz == 0u) firstz = i;
        d[i] = col;
    }
    if (c0 != 0u && firstz != 0u) {
        d[firstz] = c0;
        d[0] = 0u;
    }
    vram_queue_op((u32 *)pal_lcd(half, off), st, ncolors >> 1);
    s_st.pal_uploads++;
}

/* returns the palette byte offset inside the half, or -1 */
static int get_pal(u16 clut, int is8, u8 *t0, u16 *out_zmask) {
    u32 gen = clut_gen(clut, is8 ? 256u : 16u);
    if (!is8) {
        PalEntry *p = s_p4[s_back];
        u32 h = ((u32)clut * 2654435761u) >> 16;
        u32 k, victim = 0xFFFFFFFFu, vage = 0xFFFFFFFFu;
        h %= PAL4_ENTRIES;
        for (k = 0; k < PAL4_PROBE; k++) {
            u32 idx = (h + k) % PAL4_ENTRIES;
            PalEntry *e = &p[idx];
            if (e->valid && e->clut == clut) {
                if (e->gen != gen) {
                    queue_pal(idx * 32u, clut, 16u);
                    e->t0 = clut_flags(clut, 16u, &e->zmask);
                    e->gen = gen;
                }
                e->age = ++s_age;
                e->frame = s_frame;
                *t0 = e->t0;
                if (out_zmask) *out_zmask = e->zmask;
                return (int)(idx * 32u);
            }
            if (!e->valid) {
                if (vage != 0u) {
                    victim = idx;
                    vage = 0u;
                }
            } else if ((s_frame - e->frame) > 1u && e->age < vage) {
                victim = idx;
                vage = e->age;
            }
        }
        if (victim == 0xFFFFFFFFu) {
            s_frame_pal_overflow++; DBGC(g_dbg_p4o_f++;)
            return -1;
        }
        p[victim].valid = 1;
        p[victim].clut = clut;
        p[victim].gen = gen;
        p[victim].age = ++s_age;
        p[victim].frame = s_frame;
        queue_pal(victim * 32u, clut, 16u);
        p[victim].t0 = clut_flags(clut, 16u, &p[victim].zmask);
        *t0 = p[victim].t0;
        if (out_zmask) *out_zmask = p[victim].zmask;
        return (int)(victim * 32u);
    } else {
        PalEntry *p = s_p8[s_back];
        u32 k, victim = 0xFFFFFFFFu, vage = 0xFFFFFFFFu;
        for (k = 0; k < PAL8_ENTRIES; k++) {
            PalEntry *e = &p[k];
            if (e->valid && e->clut == clut) {
                if (e->gen != gen) {
                    queue_pal(PAL8_BASE + k * 512u, clut, 256u);
                    e->t0 = clut_flags(clut, 256u, &e->zmask);
                    e->gen = gen;
                }
                e->age = ++s_age;
                e->frame = s_frame;
                *t0 = e->t0;
                if (out_zmask) *out_zmask = e->zmask;
                return (int)(PAL8_BASE + k * 512u);
            }
            if (!e->valid) {
                if (vage != 0u) {
                    victim = k;
                    vage = 0u;
                }
            } else if ((s_frame - e->frame) > 1u && e->age < vage) {
                victim = k;
                vage = e->age;
            }
        }
        if (victim == 0xFFFFFFFFu) {
            s_frame_pal_overflow++; DBGC(g_dbg_p8o_f++;)
            return -1;
        }
        p[victim].valid = 1;
        p[victim].clut = clut;
        p[victim].gen = gen;
        p[victim].age = ++s_age;
        p[victim].frame = s_frame;
        queue_pal(PAL8_BASE + victim * 512u, clut, 256u);
        p[victim].t0 = clut_flags(clut, 256u, &p[victim].zmask);
        *t0 = p[victim].t0;
        if (out_zmask) *out_zmask = p[victim].zmask;
        return (int)(PAL8_BASE + victim * 512u);
    }
}

/* lowest set bit of a 5-bit window mask as a size: mask 0x1C (texels 32..255 replaced) keeps u & 31, a 32-texel window */
static u32 win_log2(u32 mask) {
    u32 b = 0;
    if (mask == 0u) return 5u;     /* no window on this axis: the whole 256 texels */
    while (!(mask & 1u)) { mask >>= 1; b++; }
    return b;
}

static int bind_window(u8 tp, u8 cx, u8 cy, u16 clut, u32 tw, int *voff, int *semi) {
    const u32 mx = tw & 31u, my = (tw >> 5) & 31u, offx = (tw >> 10) & 31u, offy = (tw >> 15) & 31u;
    const u32 lw = win_log2(mx), lh = win_log2(my);
    const u8 wtp = (u8)(4u + tp);
    const u8 n = (u8)((lw << 5) | ((offx & mx) & 31u));
    const u8 vh = (u8)((lh << 5) | ((offy & my) & 31u));
    int slot, pal = 0;
    u8 t0 = 0;
    u32 tex;
    if (tp != 2u) {
        pal = get_pal(clut, tp == 1u, &t0, NULL);
        if (pal < 0) return 0;
    }
    slot = get_window(cx, cy, wtp, n, vh);
    if (slot == -2) return -1;
    if (slot < 0) return 0;
    tex = (((u32)s_back * SLOTS_PER_HALF + (u32)slot) * (SLOT_BYTES >> 3)) | ((u32)lw << 20) | ((u32)lh << 23) |
          (1u << 16) | (1u << 17) |
          ((u32)(tp == 0u ? GL_RGB16 : tp == 1u ? GL_RGB256 : GL_RGBA) << 26);
    if ((t0 & 1u) && tp != 2u) tex |= (u32)GL_TEXTURE_COLOR0_TRANSPARENT;
    *voff = 0;
    *semi = tp < 2u ? (int)((t0 >> 1) & 1u) : 1;
    nds_gx_tex_format(tex);
    if (tp != 2u) nds_gx_pal_format(((u32)s_back * PAL_HALF_BYTES + (u32)pal) >> 4);
    s_lb_key = 0xFFFFFFFFu;
    return 1;
}

#ifndef NDS_A3I5
#define NDS_A3I5 1
#endif

#define BIND_CACHE 256u
typedef struct { u32 key, gen, frame, tex, pal; s16 voff; u8 semi; } BindCache;
static BindCache s_bc[BIND_CACHE];

ITCM_CODE int ntex_bind(u16 tpage, u16 clut, u8 umax, u8 vmin, u8 vmax, int add, u32 texwin, int *voff, int *semi) {
    u8 tp = (u8)((tpage >> 7) & 3u);
    u8 cx = (u8)(tpage & 0xFu);
    u8 cy = (u8)((tpage >> 4) & 1u);
    u8 n;
    u32 key;
    int slot, pal = 0;
    u8 t0 = 0;
    u16 zmask = 0;
    u8 vh_orig = (u8)(((vmin / BAND_ROWS) << 3) | (vmax / BAND_ROWS)), vh = vh_orig, got_vh = 7u;
    u32 tex;

    if (tp == 3u) {
        tp = 2u;
    }
    texwin &= 0xFFFFFu;
    if (texwin) {
        int r = bind_window(tp, cx, cy, clut, texwin, voff, semi);
        if (r >= 0) {
            return r;
        }
    }
    if (tp == 0u && add && NDS_A3I5) {
        tp = 3u;   /* internal: the 4bpp page as A3I5 with the CLUT's brightness as alpha (additive blends) */
    }
#ifndef NDS_TEX_BUDDY
#define NDS_TEX_BUDDY 1
#endif
#if NDS_TEX_BUDDY
    if (tp == 0u || tp == 3u) {
        /* Binary-buddy band alignment ([0..1],[2..3],[4..5],[6..7], [0..3],[4..7], [0..7]):
         * eliminates overlapping sub-band fragmentation AND improves bind-cache key hits. */
        u32 lo = (u32)(vh >> 3), hi = (u32)(vh & 7u), d = lo ^ hi;
        if (d <= 1u) { lo &= ~1u; hi = lo | 1u; }
        else if (d <= 3u) { lo &= ~3u; hi = lo | 3u; }
        else { lo = 0u; hi = 7u; }
        vh = (u8)((lo << 3) | hi);
    }
#endif
    if (tp < 2u) hull_record(cx, cy, tp, vh_orig);
    n = tp == 0u ? 1u : tp == 1u ? (umax < 128u ? 1u : 2u) : tp == 3u ? 2u : (umax < 64u ? 1u : umax < 128u ? 2u : 4u);
    key = ((u32)cx) | ((u32)cy << 4) | ((u32)tp << 5) | ((u32)n << 7) | ((u32)vh_orig << 10) | ((tp != 2u ? (u32)clut : 0u) << 16);
    if (key == s_lb_key && s_lb_gen == s_global_gen && s_lb_frame == s_frame) {
        *voff = s_lb_voff;
        *semi = s_lb_semi;
        nds_gx_tex_format(s_lb_tex);
        if (tp != 2u) nds_gx_pal_format(s_lb_pal);
        return 1;
    }
    {
        /* a small per-frame cache of earlier binds (same validity as the last-bind one: frame and generation) */
        BindCache *bc = &s_bc[(key ^ (key >> 7) ^ (key >> 16) ^ (key >> 23)) & (BIND_CACHE - 1u)];
        if (bc->key == key && bc->gen == s_global_gen && bc->frame == s_frame) {
            s_lb_key = key; s_lb_gen = s_global_gen; s_lb_frame = s_frame;
            s_lb_voff = *voff = bc->voff;
            s_lb_semi = *semi = bc->semi;
            s_lb_tex = bc->tex;
            nds_gx_tex_format(bc->tex);
            if (tp != 2u) { s_lb_pal = bc->pal; nds_gx_pal_format(bc->pal); }
            return 1;
        }
    }
    if (tp != 2u) {
        pal = get_pal(clut, tp == 1u, &t0, &zmask);
        if (pal < 0) {
            return 0;
        }
        if (tp == 3u && !(t0 & 2u)) {
            tp = 0u;   /* no semi-transparent texels: drawn opaque, the plain 4bpp texture */
            n = 1u;
        }
    }
    {
        u8 remap = (u8)((tp < 2u && (t0 & 4u)) ? 1u : 0u);
        if (remap && tp == 0u) {
            /* Only remap if the actual 4bpp texels in this band use a zero-CLUT index > 0
             * (or use index 0 when CLUT[0] != 0 and was swapped to firstz). */
            u16 used_m = page_band_nib_mask(cx, cy, (u32)(vh >> 3), (u32)(vh & 7u));
            u16 affected = (u16)(zmask & ~1u);
            if (!(zmask & 1u)) affected |= 1u;
            if ((used_m & affected) == 0u) remap = 0u;
        }
        slot = get_page(cx, cy, tp, n, vh, vh_orig, (tp == 0u && remap) ? zmask : clut, remap, &got_vh);
    }
    if (slot < 0) {
        return 0;
    }
    tex = (((u32)s_back * SLOTS_PER_HALF + (u32)slot) * (SLOT_BYTES >> 3)) |
          ((u32)TEXTURE_SIZE_256 << 23);
    *voff = (int)((u32)(got_vh >> 3) * BAND_ROWS);
    s_lb_voff = *voff;
    if (tp == 0u) {
        tex |= ((u32)TEXTURE_SIZE_256 << 20) | ((u32)GL_RGB16 << 26);
    } else if (tp == 1u) {
        tex |= ((u32)(n == 1u ? TEXTURE_SIZE_128 : TEXTURE_SIZE_256) << 20) | ((u32)GL_RGB256 << 26);
    } else if (tp == 3u) {
        tex |= ((u32)TEXTURE_SIZE_256 << 20) | ((u32)GL_RGB32_A3 << 26);
    } else {
        tex |= ((u32)(n == 1u ? TEXTURE_SIZE_64 : n == 2u ? TEXTURE_SIZE_128 : TEXTURE_SIZE_256) << 20) |
               ((u32)GL_RGBA << 26);
    }
    if ((t0 & 1u) && tp != 3u) {
        tex |= (u32)GL_TEXTURE_COLOR0_TRANSPARENT;
    }
    *semi = tp == 3u ? 2 : tp < 2u ? (int)((t0 >> 1) & 1u) : 1;
    s_lb_semi = *semi;
    nds_gx_tex_format(tex);
    s_lb_tex = tex;
    if (tp != 2u) {
        s_lb_pal = ((u32)s_back * PAL_HALF_BYTES + (u32)pal) >> 4;
        nds_gx_pal_format(s_lb_pal);
    }
    s_lb_key = key;
    s_lb_gen = s_global_gen;
    s_lb_frame = s_frame;
    {
        BindCache *bc = &s_bc[(key ^ (key >> 7) ^ (key >> 16) ^ (key >> 23)) & (BIND_CACHE - 1u)];
        bc->key = key; bc->gen = s_global_gen; bc->frame = s_frame;
        bc->tex = tex; bc->pal = s_lb_pal; bc->voff = (s16)*voff; bc->semi = (u8)*semi;
    }
    return 1;
}

void ntex_unbind(void) {
    nds_gx_tex_format(0);
}

void ntex_before_flush(void) {
    u32 i, used = 0;
    run_pending();
    if (s_back_lcd) {
        map_half_tex(s_back);
        s_back_lcd = 0;
    }
    s_st.frame_units[0] = s_st.frame_units[1] = s_st.frame_units[2] = s_st.frame_units[3] = 0;
    for (i = 0; i < SLOTS_PER_HALF; i++) {
        if (s_ts[s_back][i].valid && s_ts[s_back][s_ts[s_back][i].owner].frame == s_frame) {
            used++;
            s_st.frame_units[s_ts[s_back][s_ts[s_back][i].owner].tp & 3u]++;
        }
    }
#ifdef MML1_DEBUG_HUD
    { u32 k, c4 = 0, c8 = 0;
      for (k = 0; k < PAL4_ENTRIES; k++) if (s_p4[s_back][k].valid && s_p4[s_back][k].frame == s_frame) c4++;
      for (k = 0; k < PAL8_ENTRIES; k++) if (s_p8[s_back][k].valid && s_p8[s_back][k].frame == s_frame) c8++;
      if (c4 > g_acc_p4max) g_acc_p4max = c4; if (c8 > g_acc_p8max) g_acc_p8max = c8; g_acc_p4o += g_dbg_p4o_f; g_acc_p8o += g_dbg_p8o_f; g_dbg_p4used = c4; g_dbg_p8used = c8; g_dbg_p4o = g_dbg_p4o_f; g_dbg_p8o = g_dbg_p8o_f; g_dbg_p4o_f = g_dbg_p8o_f = 0; }
#endif
#ifdef MML1_DEBUG_HUD
    if (s_frame_tex_overflow && s_odump_n < 12u && s_odump_len < sizeof(s_odump) - 2048u) {
        s_odump_n++;
        s_odump_len += (u32)snprintf(s_odump + s_odump_len, sizeof(s_odump) - s_odump_len, "F%u over%u:", (unsigned)s_frame, (unsigned)s_frame_tex_overflow);
        for (i = 0; i < SLOTS_PER_HALF; i++) {
            TexSlot *e = &s_ts[s_back][i];
            if (e->valid && e->head && s_odump_len < sizeof(s_odump) - 64u)
                s_odump_len += (u32)snprintf(s_odump + s_odump_len, sizeof(s_odump) - s_odump_len, " %u:%u,%u,t%u,n%u,b%u-%u,u%u%s", (unsigned)i, e->cx, e->cy, e->tp, e->nw, e->vh >> 3, e->vh & 7, e->nslots, e->frame == s_frame ? "*" : "");
        }
        s_odump[s_odump_len++] = 10;
    }
#endif
    s_st.frame_slots_used = used;
    DBGC(g_acc_to += s_frame_tex_overflow; if (used > g_acc_smax) g_acc_smax = used;)
    s_st.frame_tex_overflow = s_frame_tex_overflow;
    s_st.frame_pal_overflow = s_frame_pal_overflow;
    s_frame_tex_overflow = 0;
    s_frame_pal_overflow = 0;
}

void ntex_after_flush(void) {
    s_flush_vb = s_hw_vb;
    s_swap_pending = 0;
    s_back = 0;
    s_frame++;
    s_lb_key = 0xFFFFFFFFu;
    preframe_defrag();
}

void ntex_get_stats(NdsTexStats *out) {
    if (out) {
        *out = s_st;
    }
}

/* debug: texture + palette uploads so far (frame-time log) */
u32 nds_tex_upload_count(void) { return s_st.tex_uploads + s_st.pal_uploads; }
/* debug: counters for the frame-time log */
void nds_ft_counters(u32 *o) {
    extern u32 g_cd_reads;
    o[0] = s_st.tex_uploads; o[1] = s_st.pal_uploads; o[2] = s_st.tex_upload_bytes >> 10; o[3] = s_st.load_images;
    o[4] = s_st.swap_waits; o[5] = g_cd_reads;
}
