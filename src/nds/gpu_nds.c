#include "game_platform/game_prefix.h"
/* PS1 libgpu + NDS GX 3D Ordering-Table renderer for MML2-NDS.
 * Uses 2-instruction O(1) main-RAM PacketPlace/PacketAt (0x02000000..0x02400000),
 * sparse-tile VRAM texture cache (gpu_tex_nds.c), and mml1-nds's proven PS1->GX
 * polygon/rect decoding (raw_tex, sext11, subtractive fade, convex quad split, poly cap). */
#include "nds_port.h"
#include "nds_sdk.h"
#include "gpu_tex_nds.h"

#include "libgpu.h"
#include "draw_env.h"

#include <stdint.h>
#include <string.h>
#include <stdarg.h>
#include <stdio.h>

#define NDS_MAX_POLYS 1950u
#define NDS_MAX_VERTS 5800u

/* ---- O(1) PacketPlace / PacketAt over 4 MB DS main RAM (0x02000000..0x023FFFFF) ---- */
static uint32_t s_list_end = 0x00FFFFFFu;

uint32_t PacketPlace(const void *packet) {
    if (!packet) return 0x00FFFFFFu;
    uintptr_t a = (uintptr_t)packet;
    if (a >= 0x02000000u && a < 0x02400000u) {
        return (uint32_t)((a - 0x02000000u) >> 2);
    }
    return 0x00FFFFFFu;
}

void *PacketAt(uint32_t place) {
    if (place == 0x00FFFFFFu || place >= 0x00100000u) {
        return &s_list_end;
    }
    return (void *)(uintptr_t)(0x02000000u + (place << 2));
}

/* ---- GX state ---- */
DTCM_BSS uint32_t g_nds_tex_format = 0;
DTCM_BSS uint32_t g_nds_pal_format = 0;
#define s_tex_format g_nds_tex_format
#define s_pal_format g_nds_pal_format
static uint16_t s_cur_tpage = 0;
static uint32_t s_cur_texwin = 0;
static int16_t s_off_x = 0, s_off_y = 0;
static int16_t s_draw_x = 0, s_draw_y = 0;
static int16_t s_draw_w = 320, s_draw_h = 240;
static uint32_t s_poly_submitted = 0;
static uint32_t s_vtx_submitted = 0;
static uint32_t s_semi_id = 0;
static int32_t s_video_mode = 0;
static int s_disp_mask = 0;
static void (*s_vsync_cb)(void) = NULL;
static volatile uint32_t s_vblank_count = 0;
static uint32_t s_present_vb = 0xFFFFFFFFu;
static uint32_t s_last_tex_fmt = 0xFFFFFFFFu;
static uint32_t s_last_pal_fmt = 0xFFFFFFFFu;
static uint32_t s_last_poly_fmt = 0xFFFFFFFFu;

static inline void gx_set_tex(uint32_t tex, uint32_t pal) {
    if (tex != s_last_tex_fmt) { GFX_TEX_FORMAT = tex; s_last_tex_fmt = tex; }
    if (pal != s_last_pal_fmt) { GFX_PAL_FORMAT = pal; s_last_pal_fmt = pal; }
}
static inline void gx_set_notex(void) {
    if (s_last_tex_fmt != 0u) { GFX_TEX_FORMAT = 0u; s_last_tex_fmt = 0u; }
}
static inline void gx_set_poly(uint32_t fmt) {
    if (fmt != s_last_poly_fmt) { GFX_POLY_FORMAT = fmt; s_last_poly_fmt = fmt; }
}

uint32_t g_nds_last_polys = 0;
uint32_t g_nds_last_verts = 0;
uint32_t g_nds_last_tex_drops = 0;
uint32_t g_nds_last_cap_drops = 0;
static uint32_t s_tex_drops = 0;
static uint32_t s_cap_drops = 0;
static uint32_t s_frame_num = 0;
static int s_dbg_printed = 0;
uint32_t g_nds_vblanks = 0;
uint32_t g_nds_loadimg_calls = 0;
uint32_t g_nds_loadimg_px = 0;

void nds_gx_tex_format(u32 v) { g_nds_tex_format = v; }
void nds_gx_pal_format(u32 v) { g_nds_pal_format = v; }

extern void (*g_vblank_hook)(void);
extern void ntex_flush_issued(void);

static void on_vblank_irq(void) {
    s_vblank_count++;
    g_nds_vblanks = s_vblank_count;
    if (s_vsync_cb) s_vsync_cb();
}

void nds_gpu_init(void) {
    videoSetMode(MODE_0_3D);
    glInit();
    glEnable(GL_TEXTURE_2D | GL_BLEND | GL_ALPHA_TEST);
    glClearColor(0, 0, 0, 31);
    glClearPolyID(63);
    glClearDepth(GL_MAX_DEPTH);
    glViewport(0, 0, 255, 191);

    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrthof32(0, 320 << 4, 240 << 4, 0, -16384, 16384);

    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();

    ntex_init();
    g_vblank_hook = on_vblank_irq;
}

void nds_gpu_begin_frame(void) {
    if (s_present_vb != 0xFFFFFFFFu) {
        while (s_vblank_count == s_present_vb || (GFX_STATUS & (1u << 27))) {
            swiWaitForVBlank();
        }
    }
    s_last_tex_fmt = 0xFFFFFFFFu;
    s_last_pal_fmt = 0xFFFFFFFFu;
    s_last_poly_fmt = 0xFFFFFFFFu;
    s_frame_num++;
    g_nds_last_polys = s_poly_submitted;
    g_nds_last_verts = s_vtx_submitted;
    g_nds_last_tex_drops = s_tex_drops;
    g_nds_last_cap_drops = s_cap_drops;
    s_poly_submitted = 0;
    s_vtx_submitted = 0;
    s_tex_drops = 0;
    s_cap_drops = 0;
    s_semi_id = 0;
    s_cur_tpage = 0;
    s_cur_texwin = 0;
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
}

void nds_gpu_present_frame(void) {
    ntex_before_flush();
    if (s_present_vb != 0xFFFFFFFFu && s_poly_submitted > 4u) {
        while ((uint32_t)(s_vblank_count - s_present_vb) < 2u) {
            swiWaitForVBlank();
        }
    }
    glFlush(0);
    s_present_vb = s_vblank_count;
    ntex_after_flush();
}

void nds_gpu_upload_rect(int x, int y, int w, int h, const uint16_t *pixels) {
    g_nds_loadimg_calls++; g_nds_loadimg_px += (uint32_t)(w * h);
    if (w <= 0 || h <= 0 || !pixels) return;
    ntex_load_begin((u16)x, (u16)y, (u16)w, (u16)h);
    uint32_t words = ((uint32_t)w * (uint32_t)h + 1u) >> 1;
    if (((uintptr_t)pixels & 3u) == 0u) {
        ntex_load_feed((const u32 *)pixels, words);
    } else {
        uint32_t tmp[64];
        const uint8_t *src = (const uint8_t *)pixels;
        uint32_t rem = words;
        while (rem > 0u) {
            uint32_t n = rem > 64u ? 64u : rem;
            memcpy(tmp, src, n * 4u);
            ntex_load_feed(tmp, n);
            src += n * 4u;
            rem -= n;
        }
    }
    ntex_load_cancel();
}

/* ---- PS1 -> GX helpers (from mml1-nds) ---- */
static inline int32_t clamp_s32(int32_t v, int32_t lo, int32_t hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline int16_t sext11(uint32_t v) {
    v &= 0x7FFu;
    if (v & 0x400u) v |= 0xFFFFF800u;
    return (int16_t)(int32_t)v;
}

static inline uint8_t mod_color(uint8_t c, int is_textured, int raw_tex) {
    if (!is_textured) return c;
    if (raw_tex) return 255u;
    return (c >= 128u) ? 255u : (uint8_t)(c << 1);
}

static inline uint16_t rgb8_to_nds(uint8_t r, uint8_t g, uint8_t b) {
    return (uint16_t)((r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10));
}

static inline int16_t next_poly_z(void) {
    return (int16_t)(-15800 + (int32_t)s_poly_submitted * 7);
}

static inline uint32_t pack_vtx_xy(int16_t sx, int16_t sy) {
    int32_t px = clamp_s32((int32_t)sx + (int32_t)s_off_x - (int32_t)s_draw_x, -2047, 2047);
    int32_t py = clamp_s32((int32_t)sy + (int32_t)s_off_y - (int32_t)s_draw_y, -2047, 2047);
    return ((uint32_t)(uint16_t)(py << 4) << 16) | (uint16_t)(px << 4);
}

static inline void emit_vtx(int16_t sx, int16_t sy, int16_t z) {
    GFX_VERTEX16 = pack_vtx_xy(sx, sy);
    GFX_VERTEX16 = (uint32_t)(uint16_t)z;
    s_vtx_submitted++;
}

static inline void emit_vtx_xy(int16_t sx, int16_t sy) {
    GFX_VERTEX_XY = pack_vtx_xy(sx, sy);
    s_vtx_submitted++;
}

/* Emit a vertex at exact integer DS screen pixel (dx, dy) in 256x192 space.
 * In glOrthof32(0, 320<<4, 240<<4, 0), 1 DS pixel = (320<<4)/256 = 20 exact ortho units! */
static inline void emit_vtx_dspx(int32_t dx, int32_t dy, int16_t z) {
    int32_t rx = clamp_s32(dx * 20, -32760, 32760);
    int32_t ry = clamp_s32(dy * 20, -32760, 32760);
    GFX_VERTEX16 = ((uint32_t)(uint16_t)ry << 16) | (uint16_t)rx;
    GFX_VERTEX16 = (uint32_t)(uint16_t)z;
    s_vtx_submitted++;
}

static ITCM_CODE int quad_convex(const int16_t *x, const int16_t *y) {
    static const uint8_t o[4] = {0, 1, 3, 2};
    int pos = 0, neg = 0;
    for (int k = 0; k < 4; k++) {
        uint8_t a = o[k], b = o[(k + 1) & 3], c = o[(k + 2) & 3];
        int32_t cr = ((int32_t)x[b] - x[a]) * ((int32_t)y[c] - y[b]) -
                     ((int32_t)y[b] - y[a]) * ((int32_t)x[c] - x[b]);
        if (cr > 0) pos++;
        else if (cr < 0) neg++;
        else return 0;
    }
    return pos == 4 || neg == 4;
}

/* ---- PS1 drawing area (GP0 E3/E4) scissor, in absolute VRAM coordinates, inclusive edges ----
 * The minimap draws 16 unclipped 64x64 sprites (plus icons/arrow) and relies on a 72x72 DR_AREA
 * to window them; menus/text also scissor with DR_AREA. Without this, the minimap spills over
 * most of the screen. */
static int16_t s_clip_x0 = 0, s_clip_y0 = 0, s_clip_x1 = 1023, s_clip_y1 = 511;
static uint8_t s_scissor_active = 0;
static inline void update_scissor_flag(void) {
    s_scissor_active = (s_clip_x0 > s_draw_x || s_clip_y0 > s_draw_y || s_clip_x1 < s_draw_x + s_draw_w - 1 || s_clip_y1 < s_draw_y + s_draw_h - 1) ? 1u : 0u;
}

static inline int16_t clamp_area_x(int32_t v) { return (int16_t)(v < 0 ? 0 : (v > 1023 ? 1023 : v)); }
static inline int16_t clamp_area_y(int32_t v) { return (int16_t)(v < 0 ? 0 : (v > 511 ? 511 : v)); }

typedef struct { int32_t x, y, u, v, r, g, b; } ClipVtx; /* x,y,u,v in 1/16 units */
/* Static scratch: keeps draw_primitive's stack frame small (DTCM user stack can overflow into .bss/.data) */
static ClipVtx s_clip_tmp[12];
static ClipVtx s_clip_poly[12];

static int clip_poly_edge(const ClipVtx *in, int n, ClipVtx *out, int edge) {
    int m = 0;
    const int32_t lim_l = (int32_t)s_clip_x0 << 4, lim_r = ((int32_t)s_clip_x1 + 1) << 4;
    const int32_t lim_t = (int32_t)s_clip_y0 << 4, lim_b = ((int32_t)s_clip_y1 + 1) << 4;
    for (int i = 0; i < n; i++) {
        const ClipVtx *a = &in[i], *b = &in[(i + 1) % n];
        int32_t da, db, lim;
        switch (edge) {
            case 0: lim = lim_l; da = a->x - lim; db = b->x - lim; break;
            case 1: lim = lim_r; da = lim - a->x; db = lim - b->x; break;
            case 2: lim = lim_t; da = a->y - lim; db = b->y - lim; break;
            default: lim = lim_b; da = lim - a->y; db = lim - b->y; break;
        }
        int ain = da >= 0, bin = db >= 0;
        if (ain) out[m++] = *a;
        if (ain != bin) {
            int32_t den = da - db;
            ClipVtx c;
            #define LERP(f) (a->f + (int32_t)(((int64_t)(b->f - a->f) * da) / den))
            c.x = LERP(x); c.y = LERP(y); c.u = LERP(u); c.v = LERP(v);
            c.r = LERP(r); c.g = LERP(g); c.b = LERP(b);
            #undef LERP
            if (edge < 2) c.x = lim; else c.y = lim;
            out[m++] = c;
        }
    }
    return m;
}

/* Clip convex polygon (absolute 1/16 coords) against the drawing area. Returns new vertex count. */
static int clip_poly_area(ClipVtx *poly, int n) {
    int inside = 1, outside = 0;
    const int32_t lim_l = (int32_t)s_clip_x0 << 4, lim_r = ((int32_t)s_clip_x1 + 1) << 4;
    const int32_t lim_t = (int32_t)s_clip_y0 << 4, lim_b = ((int32_t)s_clip_y1 + 1) << 4;
    int all_l = 1, all_r = 1, all_t = 1, all_b = 1;
    for (int i = 0; i < n; i++) {
        if (poly[i].x < lim_l || poly[i].x > lim_r || poly[i].y < lim_t || poly[i].y > lim_b) inside = 0;
        if (poly[i].x >= lim_l) all_l = 0;
        if (poly[i].x <= lim_r) all_r = 0;
        if (poly[i].y >= lim_t) all_t = 0;
        if (poly[i].y <= lim_b) all_b = 0;
    }
    outside = all_l || all_r || all_t || all_b;
    if (inside) return n;
    if (outside) return 0;
    for (int e = 0; e < 4 && n > 0; e++) {
        n = clip_poly_edge(poly, n, s_clip_tmp, e);
        for (int i = 0; i < n; i++) poly[i] = s_clip_tmp[i];
    }
    return n;
}

static inline void emit_vtx_abs16(int32_t ax16, int32_t ay16, int16_t z) {
    int32_t px = clamp_s32(ax16 - ((int32_t)s_draw_x << 4), -32760, 32760);
    int32_t py = clamp_s32(ay16 - ((int32_t)s_draw_y << 4), -32760, 32760);
    GFX_VERTEX16 = ((uint32_t)(uint16_t)py << 16) | (uint16_t)px;
    GFX_VERTEX16 = (uint32_t)(uint16_t)z;
    s_vtx_submitted++;
}

static ITCM_CODE void draw_primitive(const uint32_t *p, uint32_t count) {
    if (count == 0) return;
    uint32_t w0 = p[0];
    uint8_t cmd = (uint8_t)(w0 >> 24);

    /* Environment commands (0xE1..0xE6) — DR_MODE/DR_AREA can pack 2 words in one OT node */
    if ((cmd & 0xE0u) == 0xE0u) {
        for (uint32_t k = 0; k < count; k++) {
            uint32_t wk = p[k];
            uint8_t ck = (uint8_t)(wk >> 24);
            if (ck == 0xE1u) {
                s_cur_tpage = (uint16_t)(wk & 0x9FFu);
            } else if (ck == 0xE2u) {
                s_cur_texwin = wk & 0x000FFFFFu;
            } else if (ck == 0xE3u) {
                s_clip_x0 = (int16_t)(wk & 0x3FFu);
                s_clip_y0 = (int16_t)((wk >> 10) & 0x1FFu);
                update_scissor_flag();
            } else if (ck == 0xE4u) {
                s_clip_x1 = (int16_t)(wk & 0x3FFu);
                s_clip_y1 = (int16_t)((wk >> 10) & 0x1FFu);
                update_scissor_flag();
            } else if (ck == 0xE5u) {
                s_off_x = sext11(wk);
                s_off_y = sext11(wk >> 11);
            }
        }
        return;
    }

    if (s_poly_submitted + 2u >= NDS_MAX_POLYS || s_vtx_submitted + 8u >= NDS_MAX_VERTS) {
        s_cap_drops++;
        return;
    }

    /* Ultra-fast path for opaque textured quads (FT4: 0x2C/0x2D, GT4: 0x3C/0x3D) when unclipped */
    if (__builtin_expect(!s_scissor_active && ((cmd & 0xEEu) == 0x2Cu), 1)) {
        const int is_gouraud = (cmd & 0x10u) != 0;
        const int is_raw     = (cmd & 0x01u) != 0;
        uint32_t xy0, uv0, xy1, uv1, xy2, uv2, xy3, uv3;
        uint32_t c0 = w0, c1 = w0, c2 = w0, c3 = w0;
        if (!is_gouraud) {
            xy0 = p[1]; uv0 = p[2];
            xy1 = p[3]; uv1 = p[4];
            xy2 = p[5]; uv2 = p[6];
            xy3 = p[7]; uv3 = p[8];
        } else {
            xy0 = p[1]; uv0 = p[2];
            c1  = p[3]; xy1 = p[4]; uv1 = p[5];
            c2  = p[6]; xy2 = p[7]; uv2 = p[8];
            c3  = p[9]; xy3 = p[10]; uv3 = p[11];
        }
        uint16_t clut = (uint16_t)(uv0 >> 16);
        uint16_t tpage = (uint16_t)(uv1 >> 16);
        s_cur_tpage = tpage & 0x9FFu;
        uint8_t u0 = (uint8_t)uv0, v0 = (uint8_t)(uv0 >> 8);
        uint8_t u1 = (uint8_t)uv1, v1 = (uint8_t)(uv1 >> 8);
        uint8_t u2 = (uint8_t)uv2, v2 = (uint8_t)(uv2 >> 8);
        uint8_t u3 = (uint8_t)uv3, v3 = (uint8_t)(uv3 >> 8);
        uint8_t umax = u0; if (u1 > umax) umax = u1; if (u2 > umax) umax = u2; if (u3 > umax) umax = u3;
        uint8_t vmin = v0; if (v1 < vmin) vmin = v1; if (v2 < vmin) vmin = v2; if (v3 < vmin) vmin = v3;
        uint8_t vmax = v0; if (v1 > vmax) vmax = v1; if (v2 > vmax) vmax = v2; if (v3 > vmax) vmax = v3;
        int voff = 0, semi = 1;
        if (!ntex_bind(tpage, clut, umax, vmin, vmax, 0, s_cur_texwin, &voff, &semi)) {
            s_tex_drops++;
            return;
        }
        if (voff) { v0 = (uint8_t)(v0 - voff); v1 = (uint8_t)(v1 - voff); v2 = (uint8_t)(v2 - voff); v3 = (uint8_t)(v3 - voff); }
        gx_set_tex(g_nds_tex_format, g_nds_pal_format);
        gx_set_poly(POLY_ALPHA(31) | POLY_CULL_NONE | POLY_ID(0) | POLY_DEPTH_TEST_LESS | POLY_MODULATION);
        int16_t vx[4] = { sext11(xy0), sext11(xy1), sext11(xy2), sext11(xy3) };
        int16_t vy[4] = { sext11(xy0 >> 16), sext11(xy1 >> 16), sext11(xy2 >> 16), sext11(xy3 >> 16) };
        int16_t z = next_poly_z();
        uint16_t nc0 = is_raw ? 0x7FFFu : rgb8_to_nds(mod_color((uint8_t)c0, 1, 0), mod_color((uint8_t)(c0 >> 8), 1, 0), mod_color((uint8_t)(c0 >> 16), 1, 0));
        if (__builtin_expect(quad_convex(vx, vy), 1)) {
            GFX_BEGIN = GL_QUADS;
            GFX_COLOR = nc0;
            GFX_TEX_COORD = TEXTURE_PACK(inttot16(u0), inttot16(v0));
            GFX_VERTEX16 = pack_vtx_xy(vx[0], vy[0]);
            GFX_VERTEX16 = (uint32_t)(uint16_t)z;
            if (is_gouraud && !is_raw) GFX_COLOR = rgb8_to_nds(mod_color((uint8_t)c1, 1, 0), mod_color((uint8_t)(c1 >> 8), 1, 0), mod_color((uint8_t)(c1 >> 16), 1, 0));
            GFX_TEX_COORD = TEXTURE_PACK(inttot16(u1), inttot16(v1));
            GFX_VERTEX_XY = pack_vtx_xy(vx[1], vy[1]);
            if (is_gouraud && !is_raw) GFX_COLOR = rgb8_to_nds(mod_color((uint8_t)c3, 1, 0), mod_color((uint8_t)(c3 >> 8), 1, 0), mod_color((uint8_t)(c3 >> 16), 1, 0));
            GFX_TEX_COORD = TEXTURE_PACK(inttot16(u3), inttot16(v3));
            GFX_VERTEX_XY = pack_vtx_xy(vx[3], vy[3]);
            if (is_gouraud && !is_raw) GFX_COLOR = rgb8_to_nds(mod_color((uint8_t)c2, 1, 0), mod_color((uint8_t)(c2 >> 8), 1, 0), mod_color((uint8_t)(c2 >> 16), 1, 0));
            GFX_TEX_COORD = TEXTURE_PACK(inttot16(u2), inttot16(v2));
            GFX_VERTEX_XY = pack_vtx_xy(vx[2], vy[2]);
            s_vtx_submitted += 4u;
            s_poly_submitted++;
        } else {
            uint16_t nc1 = (!is_gouraud || is_raw) ? nc0 : rgb8_to_nds(mod_color((uint8_t)c1, 1, 0), mod_color((uint8_t)(c1 >> 8), 1, 0), mod_color((uint8_t)(c1 >> 16), 1, 0));
            uint16_t nc2 = (!is_gouraud || is_raw) ? nc0 : rgb8_to_nds(mod_color((uint8_t)c2, 1, 0), mod_color((uint8_t)(c2 >> 8), 1, 0), mod_color((uint8_t)(c2 >> 16), 1, 0));
            uint16_t nc3 = (!is_gouraud || is_raw) ? nc0 : rgb8_to_nds(mod_color((uint8_t)c3, 1, 0), mod_color((uint8_t)(c3 >> 8), 1, 0), mod_color((uint8_t)(c3 >> 16), 1, 0));
            GFX_BEGIN = GL_TRIANGLES;
            GFX_COLOR = nc0; GFX_TEX_COORD = TEXTURE_PACK(inttot16(u0), inttot16(v0)); GFX_VERTEX16 = pack_vtx_xy(vx[0], vy[0]); GFX_VERTEX16 = (uint32_t)(uint16_t)z;
            if (is_gouraud && !is_raw) GFX_COLOR = nc1; GFX_TEX_COORD = TEXTURE_PACK(inttot16(u1), inttot16(v1)); GFX_VERTEX_XY = pack_vtx_xy(vx[1], vy[1]);
            if (is_gouraud && !is_raw) GFX_COLOR = nc2; GFX_TEX_COORD = TEXTURE_PACK(inttot16(u2), inttot16(v2)); GFX_VERTEX_XY = pack_vtx_xy(vx[2], vy[2]);
            if (is_gouraud && !is_raw) GFX_COLOR = nc1; GFX_TEX_COORD = TEXTURE_PACK(inttot16(u1), inttot16(v1)); GFX_VERTEX_XY = pack_vtx_xy(vx[1], vy[1]);
            if (is_gouraud && !is_raw) GFX_COLOR = nc3; GFX_TEX_COORD = TEXTURE_PACK(inttot16(u3), inttot16(v3)); GFX_VERTEX_XY = pack_vtx_xy(vx[3], vy[3]);
            if (is_gouraud && !is_raw) GFX_COLOR = nc2; GFX_TEX_COORD = TEXTURE_PACK(inttot16(u2), inttot16(v2)); GFX_VERTEX_XY = pack_vtx_xy(vx[2], vy[2]);
            s_vtx_submitted += 6u;
            s_poly_submitted += 2u;
        }
        return;
    }

    /* Polygons (0x20..0x3F) */
    if ((cmd & 0xE0u) == 0x20u) {
        int is_quad    = (cmd & 0x08u) != 0;
        int is_tex     = (cmd & 0x04u) != 0;
        int is_gouraud = (cmd & 0x10u) != 0;
        int is_semi    = (cmd & 0x02u) != 0;
        int is_raw     = (cmd & 0x01u) != 0;
        int nverts     = is_quad ? 4 : 3;

        int16_t vx[4], vy[4];
        uint8_t r[4], g[4], b[4];
        uint8_t vu[4] = {0}, vv[4] = {0};
        uint16_t clut = 0, tpage = s_cur_tpage;

        int idx = 0;
        for (int v = 0; v < nverts; v++) {
            uint32_t cw = (v == 0 || is_gouraud) ? p[idx++] : w0;
            r[v] = mod_color((uint8_t)(cw & 0xFFu), is_tex, is_raw);
            g[v] = mod_color((uint8_t)((cw >> 8) & 0xFFu), is_tex, is_raw);
            b[v] = mod_color((uint8_t)((cw >> 16) & 0xFFu), is_tex, is_raw);
            uint32_t xy = p[idx++];
            vx[v] = sext11(xy);
            vy[v] = sext11(xy >> 16);
            if (is_tex) {
                uint32_t uv = p[idx++];
                vu[v] = (uint8_t)(uv & 0xFFu);
                vv[v] = (uint8_t)((uv >> 8) & 0xFFu);
                if (v == 0) clut = (uint16_t)(uv >> 16);
                if (v == 1) {
                    tpage = (uint16_t)(uv >> 16);
                    s_cur_tpage = tpage & 0x9FFu;
                }
            }
        }

        if (__builtin_expect(s_scissor_active, 0)) {
            const int32_t cl = s_clip_x0, cr = (int32_t)s_clip_x1 + 1;
            const int32_t ct = s_clip_y0, cb = (int32_t)s_clip_y1 + 1;
            int all_l = 1, all_r = 1, all_t = 1, all_b = 1;
            for (int v = 0; v < nverts; v++) {
                int32_t ax = (int32_t)vx[v] + s_off_x, ay = (int32_t)vy[v] + s_off_y;
                if (ax >= cl) all_l = 0;
                if (ax <= cr) all_r = 0;
                if (ay >= ct) all_t = 0;
                if (ay <= cb) all_b = 0;
            }
            if (all_l || all_r || all_t || all_b) return;
        }

        uint32_t poly_alpha = is_semi ? POLY_ALPHA(16) : POLY_ALPHA(31);
        int tex_alpha = 0;
        if (is_tex) {
            uint8_t umax = 0, vmin = 255, vmax = 0;
            for (int v = 0; v < nverts; v++) {
                if (vu[v] > umax) umax = vu[v];
                if (vv[v] < vmin) vmin = vv[v];
                if (vv[v] > vmax) vmax = vv[v];
            }
            int voff = 0, semi = 1;
            int add = is_semi && (((tpage >> 5) & 3u) != 0u);
            if (!ntex_bind(tpage, clut, umax, vmin, vmax, add, s_cur_texwin, &voff, &semi)) {
                s_tex_drops++;
                return;
            }
            if (voff) {
                for (int v = 0; v < nverts; v++) vv[v] = (uint8_t)(vv[v] - voff);
            }
            if (is_semi && !semi) {
                is_semi = 0;
                poly_alpha = POLY_ALPHA(31);
            } else if (is_semi) {
                tex_alpha = (semi == 2);
            }
            gx_set_tex(s_tex_format, s_pal_format);
        } else {
            ntex_unbind();
            gx_set_notex();
        }

        uint32_t abr_mode = ((uint32_t)tpage >> 5) & 3u;
        if (is_semi && tex_alpha) {
            if (abr_mode == 2u) {
                uint32_t sum = 0;
                for (int v = 0; v < nverts; v++) {
                    uint32_t m = r[v] > g[v] ? r[v] : g[v];
                    if (b[v] > m) m = b[v];
                    sum += m;
                    r[v] = 76; g[v] = 76; b[v] = 88;
                }
                uint32_t avg = (nverts == 4) ? (sum >> 2) : ((sum * 21846u) >> 16);
                if (avg < 8u) return;
                uint32_t a = (avg * 11u + 127u) >> 8;
                if (a < 1u) a = 1u;
                if (a > 11u) a = 11u;
                poly_alpha = POLY_ALPHA(a);
            } else {
                poly_alpha = (abr_mode == 3u) ? POLY_ALPHA(12) : POLY_ALPHA(31);
            }
        } else if (is_semi) {
            if (abr_mode == 1u) {
                poly_alpha = POLY_ALPHA(10);
            } else if (abr_mode == 2u) {
                for (int v = 0; v < nverts; v++) { r[v] = 76; g[v] = 76; b[v] = 88; }
                poly_alpha = POLY_ALPHA(8);
            } else if (abr_mode == 3u) {
                poly_alpha = POLY_ALPHA(6);
            }
        }

        int16_t z = next_poly_z();
        /* Shared POLY_ID(61) for abr==2 prevents 15+ overlapping smoke quads from stacking to opaque black on NDS GX */
        uint32_t pid = !is_semi ? 0u : (abr_mode == 2u ? 61u : (!is_tex && !is_quad ? 62u : (1u + (s_semi_id = (s_semi_id + 1u >= 60u) ? 0u : (s_semi_id + 1u)))));
        gx_set_poly(poly_alpha | POLY_CULL_NONE | POLY_ID(pid) | POLY_DEPTH_TEST_LESS | POLY_MODULATION);

        /* PS1 drawing-area scissor (only needed when DR_AREA is smaller than the draw viewport;
         * full-viewport 3D polygons are clipped in hardware by the NDS GX engine) */
        if (__builtin_expect(s_scissor_active, 0)) {
            const int32_t cl = s_clip_x0, cr = (int32_t)s_clip_x1 + 1;
            const int32_t ct = s_clip_y0, cb = (int32_t)s_clip_y1 + 1;
            int inside = 1, all_l = 1, all_r = 1, all_t = 1, all_b = 1;
            for (int v = 0; v < nverts; v++) {
                int32_t ax = (int32_t)vx[v] + s_off_x, ay = (int32_t)vy[v] + s_off_y;
                if (ax < cl || ax > cr || ay < ct || ay > cb) inside = 0;
                if (ax >= cl) all_l = 0;
                if (ax <= cr) all_r = 0;
                if (ay >= ct) all_t = 0;
                if (ay <= cb) all_b = 0;
            }
            if (all_l || all_r || all_t || all_b) return;
            if (!inside) {
                static const uint8_t perim_quad[4] = {0, 1, 3, 2};
                static const uint8_t tri_a[3] = {0, 1, 2};
                static const uint8_t tri_b[3] = {1, 3, 2};
                const uint8_t *parts[2];
                int part_n[2], nparts = 1;
                if (is_quad && !quad_convex(vx, vy)) {
                    parts[0] = tri_a; parts[1] = tri_b; part_n[0] = part_n[1] = 3; nparts = 2;
                } else if (is_quad) {
                    parts[0] = perim_quad; part_n[0] = 4;
                } else {
                    parts[0] = tri_a; part_n[0] = 3;
                }
                for (int pi = 0; pi < nparts; pi++) {
                    int n = part_n[pi];
                    for (int i = 0; i < n; i++) {
                        int v = parts[pi][i];
                        s_clip_poly[i].x = ((int32_t)vx[v] + s_off_x) << 4;
                        s_clip_poly[i].y = ((int32_t)vy[v] + s_off_y) << 4;
                        s_clip_poly[i].u = (int32_t)vu[v] << 4;
                        s_clip_poly[i].v = (int32_t)vv[v] << 4;
                        s_clip_poly[i].r = r[v]; s_clip_poly[i].g = g[v]; s_clip_poly[i].b = b[v];
                    }
                    n = clip_poly_area(s_clip_poly, n);
                    if (n < 3) continue;
                                    GFX_BEGIN = GL_TRIANGLES;
                    for (int i = 1; i + 1 < n; i++) {
                                            const int tri[3] = {0, i, i + 1};
                        for (int k = 0; k < 3; k++) {
                            const ClipVtx *c = &s_clip_poly[tri[k]];
                            GFX_COLOR = rgb8_to_nds((uint8_t)c->r, (uint8_t)c->g, (uint8_t)c->b);
                            if (is_tex) GFX_TEX_COORD = TEXTURE_PACK((int16_t)c->u, (int16_t)c->v);
                            emit_vtx_abs16(c->x, c->y, z);
                        }
                        s_poly_submitted++;
                    }
                }
                return;
            }
        }

            if (is_quad && !quad_convex(vx, vy)) {
            static const uint8_t tri_order[6] = {0, 1, 2, 1, 3, 2};
            GFX_BEGIN = GL_TRIANGLES;
            if (!is_gouraud) GFX_COLOR = rgb8_to_nds(r[0], g[0], b[0]);
            for (int i = 0; i < 6; i++) {
                uint8_t v = tri_order[i];
                if (is_gouraud) GFX_COLOR = rgb8_to_nds(r[v], g[v], b[v]);
                if (is_tex) GFX_TEX_COORD = TEXTURE_PACK(inttot16(vu[v]), inttot16(vv[v]));
                if (i == 0) emit_vtx(vx[v], vy[v], z); else emit_vtx_xy(vx[v], vy[v]);
            }
            s_poly_submitted += 2u;
            return;
        }

        GFX_BEGIN = is_quad ? GL_QUADS : GL_TRIANGLES;
        if (!is_gouraud) GFX_COLOR = rgb8_to_nds(r[0], g[0], b[0]);
        static const uint8_t kQuadOrder[4] = {0, 1, 3, 2};
        for (int i = 0; i < nverts; i++) {
            int v = is_quad ? kQuadOrder[i] : i;
            if (is_gouraud) GFX_COLOR = rgb8_to_nds(r[v], g[v], b[v]);
            if (is_tex) GFX_TEX_COORD = TEXTURE_PACK(inttot16(vu[v]), inttot16(vv[v]));
            if (i == 0) emit_vtx(vx[v], vy[v], z); else emit_vtx_xy(vx[v], vy[v]);
        }
        s_poly_submitted++;
        return;
    }

    /* Rectangles & Sprites (0x60..0x7F) */
    if ((cmd & 0xE0u) == 0x60u) {
        int is_tex  = (cmd & 0x04u) != 0;
        int is_semi = (cmd & 0x02u) != 0;
        int is_raw  = (cmd & 0x01u) != 0;
        int sz_code = (cmd >> 3) & 3;
        int16_t x = sext11(p[1]);
        int16_t y = sext11(p[1] >> 16);
        int idx = 2;
        uint8_t u = 0, v = 0;
        uint16_t clut = 0;
        if (is_tex) {
            uint32_t uv = p[idx++];
            u = (uint8_t)(uv & 0xFFu);
            v = (uint8_t)((uv >> 8) & 0xFFu);
            clut = (uint16_t)(uv >> 16);
        }
        int16_t w = 0, h = 0;
        if (sz_code == 0) {
            w = (int16_t)(p[idx] & 0x3FFu);
            h = (int16_t)((p[idx] >> 16) & 0x1FFu);
        } else if (sz_code == 1) { w = 1; h = 1; }
        else if (sz_code == 2)   { w = 8; h = 8; }
        else                     { w = 16; h = 16; }
        if (w <= 0 || h <= 0) return;

        /* PS1 drawing-area scissor: rectangles are axis-aligned, clip exactly and shift UVs */
        int spr_clipped = 0;
        {
            int32_t ax0 = (int32_t)x + s_off_x, ay0 = (int32_t)y + s_off_y;
            int32_t ax1 = ax0 + w, ay1 = ay0 + h;
            int32_t dl = 0, dt = 0;
            if (ax0 < s_clip_x0) dl = (int32_t)s_clip_x0 - ax0;
            if (ay0 < s_clip_y0) dt = (int32_t)s_clip_y0 - ay0;
            if (ax1 > (int32_t)s_clip_x1 + 1) ax1 = (int32_t)s_clip_x1 + 1;
            if (ay1 > (int32_t)s_clip_y1 + 1) ay1 = (int32_t)s_clip_y1 + 1;
            if (ax1 <= ax0 + dl || ay1 <= ay0 + dt) return;
            if (dl || dt || ax1 != ax0 + w || ay1 != ay0 + h) spr_clipped = 1;
            x = (int16_t)(x + dl);
            y = (int16_t)(y + dt);
            u = (uint8_t)(u + dl);
            v = (uint8_t)(v + dt);
            w = (int16_t)(ax1 - ax0 - dl);
            h = (int16_t)(ay1 - ay0 - dt);
        }

        uint8_t cr = mod_color((uint8_t)(w0 & 0xFFu), is_tex, is_raw);
        uint8_t cg = mod_color((uint8_t)((w0 >> 8) & 0xFFu), is_tex, is_raw);
        uint8_t cb = mod_color((uint8_t)((w0 >> 16) & 0xFFu), is_tex, is_raw);

        uint32_t poly_alpha = is_semi ? POLY_ALPHA(16) : POLY_ALPHA(31);
        int voff = 0, tex_alpha = 0;
        if (is_tex) {
            uint32_t u1 = (uint32_t)u + (uint32_t)w - 1u;
            uint32_t v1 = (uint32_t)v + (uint32_t)h - 1u;
            uint8_t umax = (uint8_t)(u1 > 255u ? 255u : u1);
            uint8_t vmax = (uint8_t)(v1 > 255u ? 255u : v1);
            int semi = 1;
            int add = is_semi && (((s_cur_tpage >> 5) & 3u) != 0u);
            if (!ntex_bind(s_cur_tpage, clut, umax, v, vmax, add, s_cur_texwin, &voff, &semi)) {
                s_tex_drops++;
                return;
            }
            if (is_semi && !semi) {
                is_semi = 0;
                poly_alpha = POLY_ALPHA(31);
            } else if (is_semi) {
                tex_alpha = (semi == 2);
            }
            gx_set_tex(s_tex_format, s_pal_format);
        } else {
            ntex_unbind();
            gx_set_notex();
        }

        if (is_semi && tex_alpha) {
            uint32_t abr = ((uint32_t)s_cur_tpage >> 5) & 3u;
            if (abr == 2u) {
                uint32_t m = cr > cg ? cr : cg;
                if (cb > m) m = cb;
                if (m < 8u) return;
                cr = 110; cg = 110; cb = 124;
                uint32_t a = (m * 5u + 127u) >> 8;
                if (a < 1u) a = 1u;
                if (a > 5u) a = 5u;
                poly_alpha = POLY_ALPHA(a);
            } else {
                poly_alpha = (abr == 3u) ? POLY_ALPHA(12) : POLY_ALPHA(31);
            }
        } else if (is_semi && !is_tex) {
            uint32_t abr = ((uint32_t)s_cur_tpage >> 5) & 3u;
            uint8_t maxc = cr > cg ? cr : cg;
            if (cb > maxc) maxc = cb;
            if (abr == 2u) {
                if (maxc == 0u) return;
                cr = cg = cb = 0;
                uint32_t a = (uint32_t)(maxc >> 3);
                if (a == 0u) a = 1u;
                if (a > 31u) a = 31u;
                poly_alpha = POLY_ALPHA(a);
            } else if (abr == 1u) {
                if (maxc == 0u) return;
                uint32_t a = (uint32_t)(maxc >> 3);
                if (a == 0u) a = 1u;
                if (a > 31u) a = 31u;
                poly_alpha = POLY_ALPHA(a);
            } else if (abr == 3u) {
                poly_alpha = POLY_ALPHA(8);
            } else {
                poly_alpha = POLY_ALPHA(16);
            }
        } else if (is_semi) {
            uint32_t abr = ((uint32_t)s_cur_tpage >> 5) & 3u;
            if (abr == 1u) {
                poly_alpha = POLY_ALPHA(10);
            } else if (abr == 2u) {
                cr = cg = cb = 0;
                poly_alpha = POLY_ALPHA(10);
            } else if (abr == 3u) {
                poly_alpha = POLY_ALPHA(6);
            }
        }

        int16_t z = next_poly_z();
        uint32_t pid = is_semi ? (1u + (s_semi_id = (s_semi_id + 1u >= 61u) ? 0u : (s_semi_id + 1u))) : 0u;
            gx_set_poly(poly_alpha | POLY_CULL_NONE | POLY_ID(pid) | POLY_DEPTH_TEST_LESS | POLY_MODULATION);
        GFX_BEGIN = GL_QUADS;
        GFX_COLOR = rgb8_to_nds(cr, cg, cb);
        int tv0 = (int)v - voff; if (tv0 < 0) tv0 = 0;
        int tv1 = tv0 + h;
        /* Crisp 1:1 native DS-pixel rendering for MML2 message font glyphs (4bpp page 0x1f, <=16x16):
         * avoids 0.8x nearest-neighbor dropping 1-pixel vertical stems and horizontal crossbars! */
        if (!spr_clipped && is_tex && ((s_cur_tpage & 0x1Fu) == 0x1Fu) && (((s_cur_tpage >> 7) & 3u) == 0u) &&
            w > 0 && w <= 16 && h > 0 && h <= 16) {
            int32_t sx = (int32_t)x + (int32_t)s_off_x - (int32_t)s_draw_x;
            int32_t sy = (int32_t)y + (int32_t)s_off_y - (int32_t)s_draw_y;
            int32_t dx = ((sx * 4 + 2) * 13108) >> 16;
            int32_t dy = ((sy * 4 + 2) * 13108) >> 16;
            GFX_TEX_COORD = TEXTURE_PACK(inttot16(u), inttot16(tv0));
            emit_vtx_dspx(dx, dy, z);
            GFX_TEX_COORD = TEXTURE_PACK(inttot16(u + w), inttot16(tv0));
            emit_vtx_dspx(dx + w, dy, z);
            GFX_TEX_COORD = TEXTURE_PACK(inttot16(u + w), inttot16(tv1));
            emit_vtx_dspx(dx + w, dy + h, z);
            GFX_TEX_COORD = TEXTURE_PACK(inttot16(u), inttot16(tv1));
            emit_vtx_dspx(dx, dy + h, z);
        } else {
            if (is_tex) GFX_TEX_COORD = TEXTURE_PACK(inttot16(u), inttot16(tv0));
            emit_vtx(x, y, z);
            if (is_tex) GFX_TEX_COORD = TEXTURE_PACK(inttot16(u + w), inttot16(tv0));
            emit_vtx_xy((int16_t)(x + w), y);
            if (is_tex) GFX_TEX_COORD = TEXTURE_PACK(inttot16(u + w), inttot16(tv1));
            emit_vtx_xy((int16_t)(x + w), (int16_t)(y + h));
            if (is_tex) GFX_TEX_COORD = TEXTURE_PACK(inttot16(u), inttot16(tv1));
            emit_vtx_xy(x, (int16_t)(y + h));
        }
        s_poly_submitted++;
    }
}

/* ---- PS1 libgpu API ---- */
ITCM_CODE unsigned long *ClearOTagR(unsigned long *ot, int n) {
    uint32_t *p = (uint32_t *)ot;
    if (!p || n <= 0) return ot;
    p[0] = 0x00FFFFFFu;
    for (int i = 1; i < n; i++) {
        p[i] = PacketPlace(&p[i - 1]);
    }
    return ot;
}

ITCM_CODE void DrawOTag(void *p) {
    if (!p) return;
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrthof32(0, s_draw_w << 4, s_draw_h << 4, 0, -16384, 16384);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();

    uint32_t cur = PacketPlace(p);
    int safety = 32768;
    while (cur < 0x00100000u && safety-- > 0) {
        const uint32_t *node = (const uint32_t *)(uintptr_t)(0x02000000u + (cur << 2));
        uint32_t tag = node[0];
        uint32_t next = tag & 0x00FFFFFFu;
        uint32_t len = tag >> 24;
        if (len > 0 && len <= 16) {
            draw_primitive(node + 1, len);
        }
        cur = next;
    }
}

void AddPrim(void *ot, void *p) {
    uint32_t *o = (uint32_t *)ot;
    uint32_t *q = (uint32_t *)p;
    q[0] = (q[0] & 0xFF000000u) | (o[0] & 0x00FFFFFFu);
    o[0] = (o[0] & 0xFF000000u) | (PacketPlace(q) & 0x00FFFFFFu);
}

int LoadImage(RECT *rect, unsigned long *p) {
    if (!rect || !p) return 0;
    nds_gpu_upload_rect(rect->x, rect->y, rect->w, rect->h, (const uint16_t *)p);
    return 1;
}

int StoreImage(RECT *rect, unsigned long *p) {
    if (!rect || !p) return 0;
    uint16_t *dst = (uint16_t *)p;
    for (int y = 0; y < rect->h; y++) {
        for (int x = 0; x < rect->w; x++) {
            dst[y * rect->w + x] = ntex_read_pixel((u16)(rect->x + x), (u16)(rect->y + y));
        }
    }
    return 1;
}

int MoveImage(RECT *rect, int x, int y) {
    if (!rect) return 0;
    ntex_move((u16)rect->x, (u16)rect->y, (u16)x, (u16)y, (u16)rect->w, (u16)rect->h);
    return 1;
}

int ClearImage(RECT *rect, unsigned char r, unsigned char g, unsigned char b) {
    if (!rect) return 0;
    u16 c15 = (u16)((r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10));
    ntex_fill((u16)rect->x, (u16)rect->y, (u16)rect->w, (u16)rect->h, c15);
    return 1;
}

DRAWENV *PutDrawEnv(DRAWENV *env) {
    if (!env) return env;
    s_draw_x = env->clip.x;
    s_draw_y = env->clip.y;
    if (env->clip.w > 0) s_draw_w = env->clip.w;
    if (env->clip.h > 0) s_draw_h = env->clip.h;
    s_off_x  = env->ofs[0];
    s_off_y  = env->ofs[1];
    s_cur_tpage = (uint16_t)(env->tpage & 0x9FFu);
    if (env->clip.w > 0 && env->clip.h > 0) {
        s_clip_x0 = clamp_area_x(env->clip.x);
        s_clip_y0 = clamp_area_y(env->clip.y);
        s_clip_x1 = clamp_area_x((int32_t)env->clip.x + env->clip.w - 1);
        s_clip_y1 = clamp_area_y((int32_t)env->clip.y + env->clip.h - 1);
        update_scissor_flag();
    }
    if (env->clip.w > 0 && env->clip.w <= 320 && env->clip.h > 0 && env->clip.h <= 240) {
        ntex_note_draw_area((u16)env->clip.x, (u16)env->clip.y,
                            (u16)(env->clip.x + env->clip.w - 1), (u16)(env->clip.y + env->clip.h - 1));
    }
    if (env->isbg) {
        glClearColor(env->r0 >> 3, env->g0 >> 3, env->b0 >> 3, 31);
    }
    return env;
}

DISPENV *PutDispEnv(DISPENV *env) { return env; }

DRAWENV *SetDefDrawEnv(DRAWENV *env, int x, int y, int w, int h) {
    memset(env, 0, sizeof(*env));
    env->clip.x = (int16_t)x; env->clip.y = (int16_t)y;
    env->clip.w = (int16_t)w; env->clip.h = (int16_t)h;
    env->ofs[0] = (int16_t)x; env->ofs[1] = (int16_t)y;
    env->dtd = 1;
    return env;
}

DISPENV *SetDefDispEnv(DISPENV *env, int x, int y, int w, int h) {
    memset(env, 0, sizeof(*env));
    env->disp.x = (int16_t)x; env->disp.y = (int16_t)y;
    env->disp.w = (int16_t)w; env->disp.h = (int16_t)h;
    env->screen.w = 256; env->screen.h = 240;
    return env;
}

void SetDrawMode(DR_MODE *p, int dfe, int dtd, int tpage, RECT *tw) {
    (void)dfe; (void)dtd; (void)tw;
    p->tag = 0x02000000u;
    p->code[0] = 0xE1000000u | ((uint32_t)tpage & 0xFFFFu);
    p->code[1] = 0xE2000000u;
}

void SetDrawTPage(DR_TPAGE *p, int dfe, int dtd, int tpage) {
    (void)dfe; (void)dtd;
    p->tag = 0x01000000u;
    p->code[0] = 0xE1000000u | ((uint32_t)tpage & 0xFFFFu);
}

void SetDrawArea(DR_AREA *p, RECT *r) {
    p->tag = 0x02000000u;
    if (r) {
        p->code[0] = 0xE3000000u | ((uint32_t)clamp_area_y(r->y) << 10) | (uint32_t)clamp_area_x(r->x);
        p->code[1] = 0xE4000000u | ((uint32_t)clamp_area_y((int32_t)r->y + r->h - 1) << 10) |
                     (uint32_t)clamp_area_x((int32_t)r->x + r->w - 1);
    } else {
        p->code[0] = 0xE3000000u;
        p->code[1] = 0xE4000000u;
    }
}

void SetDrawOffset(DR_OFFSET *p, unsigned short *ofs) {
    p->tag = 0x01000000u;
    p->code[0] = 0xE5000000u | ((uint32_t)(ofs[1] & 0x7FFu) << 11) | (ofs[0] & 0x7FFu);
}

int ResetGraph(int mode) { (void)mode; return 0; }
void SetDispMask(int mask) { s_disp_mask = mask; }
int SetGraphDebug(int level) { (void)level; return 0; }
int DrawSync(int mode) { (void)mode; return 0; }
int VSync(int mode) {
    if (mode == 0) {
        swiWaitForVBlank();
        return (int)s_vblank_count;
    }
    return (int)s_vblank_count;
}
int VSyncCallback(void (*f)(void)) { s_vsync_cb = f; return 0; }
long GetVideoMode(void) { return s_video_mode; }
void SetVideoMode(long mode) { s_video_mode = (int32_t)mode; }

int FntLoad(int tx, int ty) { (void)tx; (void)ty; return 0; }
int FntOpen(int x, int y, int w, int h, int isbg, int n) { (void)x;(void)y;(void)w;(void)h;(void)isbg;(void)n; return 0; }
int FntPrint(int id, const char *fmt, ...) { (void)id; (void)fmt; return 0; }
unsigned long *FntFlush(int id) { (void)id; return NULL; }
void SetDumpFnt(int id) { (void)id; }

unsigned short GetTPage(int tp, int abr, int x, int y) {
    return (unsigned short)(((tp & 3) << 7) | ((abr & 3) << 5) | ((y & 0x100) >> 4) | ((x & 0x3FF) >> 6) | ((y & 0x200) << 2));
}

unsigned short GetClut(int x, int y) {
    return (unsigned short)((y << 6) | ((x >> 4) & 0x3F));
}
