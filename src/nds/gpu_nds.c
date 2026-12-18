#include "game_platform/game_prefix.h"
/* PS1 libgpu + NDS GX 3D Ordering-Table renderer for MML2-NDS.
 * Uses 2-instruction O(1) main-RAM PacketPlace/PacketAt (0x02000000..0x02400000)
 * and reuses our sparse-tile VRAM texture cache (gpu_tex_nds.c). */
#include "nds_port.h"
#include "nds_sdk.h"
#include "gpu_tex_nds.h"

#include "libgpu.h"
#include "draw_env.h"

#include <stdint.h>
#include <string.h>
#include <stdarg.h>
#include <stdio.h>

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
static uint32_t s_tex_format = 0;
static uint32_t s_pal_format = 0;
static int s_cur_tpage = 0;
static uint32_t s_cur_texwin = 0;
static int s_off_x = 0, s_off_y = 0;
static int s_draw_x = 0, s_draw_y = 0;
static int s_draw_w = 320, s_draw_h = 240;
static int s_z_step = 0;
static int32_t s_video_mode = 0;
static int s_disp_mask = 0;
static void (*s_vsync_cb)(void) = NULL;
static volatile uint32_t s_vblank_count = 0;

void nds_gx_tex_format(u32 v) { s_tex_format = v; }
void nds_gx_pal_format(u32 v) { s_pal_format = v; }

extern void (*g_vblank_hook)(void);
extern void ntex_flush_issued(void);
static void on_vblank_irq(void) {
    s_vblank_count++;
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

    /* Orthographic projection matching PS1 320x240 -> DS 256x192 */
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrthof32(0, 320 << 4, 240 << 4, 0, -16384, 16384);

    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();

    ntex_init();
    g_vblank_hook = on_vblank_irq;
}

void nds_gpu_begin_frame(void) {
    s_z_step = 0;
    s_cur_tpage = 0;
    s_cur_texwin = 0;
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
}

void nds_gpu_present_frame(void) {
    ntex_before_flush();
    glFlush(GL_TRANS_MANUALSORT);
    ntex_flush_issued();
    swiWaitForVBlank();
    ntex_after_flush();
}

void nds_gpu_upload_rect(int x, int y, int w, int h, const uint16_t *pixels) {
    if (w <= 0 || h <= 0 || !pixels) return;
    ntex_load_begin((u16)x, (u16)y, (u16)w, (u16)h);
    uint32_t words = ((uint32_t)w * (uint32_t)h + 1u) >> 1;
    ntex_load_feed((const u32 *)pixels, words);
    ntex_load_cancel();
}

/* ---- GX primitive submission helpers ---- */
static inline u16 ps1_rgb_to_nds(uint32_t rgb, int is_tex) {
    int sh = is_tex ? 2 : 3;
    int r = (int)((rgb & 0xFFu) >> sh);
    int g = (int)(((rgb >> 8) & 0xFFu) >> sh);
    int b = (int)(((rgb >> 16) & 0xFFu) >> sh);
    if (r > 31) r = 31;
    if (g > 31) g = 31;
    if (b > 31) b = 31;
    return (u16)(r | (g << 5) | (b << 10));
}

static inline void submit_vtx(int16_t x, int16_t y, int z) {
    /* Map PS1 screen coordinates (0..320, 0..240) to v16 fixed 4.12?
     * With glOrthof32(0, 320<<12, 240<<12, 0, -4096, 16384<<12), GFX_VERTEX16 takes 4.12 signed 16-bit (-8..+8)!
     * So scale screen coords by 1/64 in projection instead:
     * Let's use a 1/64 scale matrix: x_v16 = x << 4 (0..5120 -> 0..1.25 in 4.12), y_v16 = y << 4, z_v16 = z. */
    GFX_VERTEX16 = ((uint32_t)(uint16_t)(y << 4) << 16) | (uint16_t)(x << 4);
    GFX_VERTEX16 = (uint32_t)(uint16_t)z;
}

static inline void set_poly_fmt(int semi, int poly_id) {
    int alpha = (semi == 1) ? 15 : 31;
    GFX_POLY_FORMAT = POLY_ALPHA(alpha) | POLY_CULL_NONE | POLY_ID(poly_id & 63) |
                      (semi ? POLY_TRANS_SET_DEPTH : 0);
}

static void draw_primitive(const uint32_t *p, uint32_t count) {
    if (count == 0) return;
    uint32_t w0 = p[0];
    uint8_t cmd = (uint8_t)(w0 >> 24);
    int z = -(8192 - s_z_step);
    if (s_z_step < 8000) s_z_step++;

    /* Setup projection once per frame? Ensure ortho matches (x<<4, y<<4) = [0..5120, 0..3840] */
    /* cmd ranges: 0x20-0x3F polygons, 0x40-0x5F lines, 0x60-0x7F rects/sprites, 0xE1-0xE6 env */
    if ((cmd & 0xE0u) == 0xE0u) {
        for (uint32_t k = 0; k < count; k++) {
            uint32_t wk = p[k];
            uint8_t ck = (uint8_t)(wk >> 24);
            if (ck == 0xE1u) {
                s_cur_tpage = (int)(wk & 0xFFFFu);
            } else if (ck == 0xE2u) {
                s_cur_texwin = wk & 0x000FFFFFu;
            } else if (ck == 0xE5u) {
                int ox = (int)(wk & 0x7FFu);
                int oy = (int)((wk >> 11) & 0x7FFu);
                if (ox & 0x400) ox -= 2048;
                if (oy & 0x400) oy -= 2048;
                s_off_x = ox;
                s_off_y = oy;
            }
        }
        return;
    }

    if ((cmd & 0xE0u) == 0x20u) {
        int is_quad    = (cmd & 0x08u) != 0;
        int is_tex     = (cmd & 0x04u) != 0;
        int is_gouraud = (cmd & 0x10u) != 0;
        int is_semi    = (cmd & 0x02u) != 0;
        int nverts     = is_quad ? 4 : 3;

        int16_t vx[4], vy[4];
        uint32_t vc[4];
        uint8_t vu[4] = {0}, vv[4] = {0};
        uint16_t clut = 0, tpage = (uint16_t)s_cur_tpage;

        int idx = 0;
        for (int v = 0; v < nverts; v++) {
            if (v == 0) {
                vc[0] = w0 & 0x00FFFFFFu;
                idx = 1;
            } else if (is_gouraud) {
                vc[v] = p[idx++] & 0x00FFFFFFu;
            } else {
                vc[v] = vc[0];
            }
            uint32_t xy = p[idx++];
            vx[v] = (int16_t)((int16_t)(xy & 0xFFFFu) + s_off_x - s_draw_x);
            vy[v] = (int16_t)((int16_t)(xy >> 16) + s_off_y - s_draw_y);
            if (is_tex) {
                uint32_t uv = p[idx++];
                vu[v] = (uint8_t)(uv & 0xFFu);
                vv[v] = (uint8_t)((uv >> 8) & 0xFFu);
                if (v == 0) clut = (uint16_t)(uv >> 16);
                if (v == 1) tpage = (uint16_t)(uv >> 16);
            }
        }

        int voff = 0, semi_out = is_semi ? 1 : 0;
        if (is_tex) {
            uint8_t umax = 0, vmin = 255, vmax = 0;
            for (int v = 0; v < nverts; v++) {
                if (vu[v] > umax) umax = vu[v];
                if (vv[v] < vmin) vmin = vv[v];
                if (vv[v] > vmax) vmax = vv[v];
            }
            int add = is_semi && (((tpage >> 5) & 3) == 1 || ((tpage >> 5) & 3) == 3);
            if (!ntex_bind(tpage, clut, umax, vmin, vmax, add, s_cur_texwin, &voff, &semi_out)) {
                return;
            }
            GFX_TEX_FORMAT = s_tex_format;
            GFX_PAL_FORMAT = s_pal_format;
        } else {
            GFX_TEX_FORMAT = 0;
        }

        set_poly_fmt(semi_out, semi_out ? 1 : 0);
        GFX_BEGIN = is_quad ? GL_QUADS : GL_TRIANGLES;
        static const int kQuadOrder[4] = { 0, 1, 3, 2 };
        for (int i = 0; i < nverts; i++) {
            int v = is_quad ? kQuadOrder[i] : i;
            if (is_tex) {
                int tv = (int)vv[v] - voff;
                if (tv < 0) tv = 0;
                GFX_TEX_COORD = TEXTURE_PACK(inttot16(vu[v]), inttot16(tv));
            }
            GFX_COLOR = ps1_rgb_to_nds(vc[v], is_tex);
            submit_vtx(vx[v], vy[v], z);
        }
        GFX_END = 0;
        return;
    }

    if ((cmd & 0xE0u) == 0x60u) {
        int is_tex  = (cmd & 0x04u) != 0;
        int is_semi = (cmd & 0x02u) != 0;
        int sz_code = (cmd >> 3) & 3;
        int16_t x = (int16_t)((int16_t)(p[1] & 0xFFFFu) + s_off_x - s_draw_x);
        int16_t y = (int16_t)((int16_t)(p[1] >> 16) + s_off_y - s_draw_y);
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
            w = (int16_t)(p[idx] & 0xFFFFu);
            h = (int16_t)(p[idx] >> 16);
        } else if (sz_code == 1) { w = 1; h = 1; }
        else if (sz_code == 2)   { w = 8; h = 8; }
        else                     { w = 16; h = 16; }

        int voff = 0, semi_out = is_semi ? 1 : 0;
        if (is_tex) {
            uint8_t umax = (uint8_t)((u + w > 255) ? 255 : (u + w));
            uint8_t vmax = (uint8_t)((v + h > 255) ? 255 : (v + h));
            if (!ntex_bind((uint16_t)s_cur_tpage, clut, umax, v, vmax, 0, s_cur_texwin, &voff, &semi_out)) {
                return;
            }
            GFX_TEX_FORMAT = s_tex_format;
            GFX_PAL_FORMAT = s_pal_format;
        } else {
            GFX_TEX_FORMAT = 0;
        }
        set_poly_fmt(semi_out, semi_out ? 2 : 0);
        GFX_BEGIN = GL_QUADS;
        GFX_COLOR = ps1_rgb_to_nds(w0 & 0x00FFFFFFu, is_tex);
        int tv0 = (int)v - voff; if (tv0 < 0) tv0 = 0;
        int tv1 = tv0 + h;
        if (is_tex) GFX_TEX_COORD = TEXTURE_PACK(inttot16(u), inttot16(tv0));
        submit_vtx(x, y, z);
        if (is_tex) GFX_TEX_COORD = TEXTURE_PACK(inttot16(u + w), inttot16(tv0));
        submit_vtx((int16_t)(x + w), y, z);
        if (is_tex) GFX_TEX_COORD = TEXTURE_PACK(inttot16(u + w), inttot16(tv1));
        submit_vtx((int16_t)(x + w), (int16_t)(y + h), z);
        if (is_tex) GFX_TEX_COORD = TEXTURE_PACK(inttot16(u), inttot16(tv1));
        submit_vtx(x, (int16_t)(y + h), z);
        GFX_END = 0;
    }
}

/* ---- PS1 libgpu API ---- */
unsigned long *ClearOTagR(unsigned long *ot, int n) {
    uint32_t *p = (uint32_t *)ot;
    if (!p || n <= 0) return ot;
    p[0] = 0x00FFFFFFu;
    for (int i = 1; i < n; i++) {
        p[i] = PacketPlace(&p[i - 1]);
    }
    return ot;
}

void DrawOTag(void *p) {
    if (!p) return;
    /* Set ortho for scaled 4.12 coordinates: (x<<4) -> 320<<4 = 5120 = 1.25 in 4.12 */
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrthof32(0, s_draw_w << 4, s_draw_h << 4, 0, -16384, 16384);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();

    uint32_t cur = PacketPlace(p);
    int safety = 32768;
    while (cur != 0x00FFFFFFu && safety-- > 0) {
        const uint32_t *node = (const uint32_t *)PacketAt(cur);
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
    s_cur_tpage = env->tpage;
    ntex_note_draw_area((u16)env->clip.x, (u16)env->clip.y,
                        (u16)(env->clip.x + env->clip.w), (u16)(env->clip.y + env->clip.h));
    if (env->isbg) {
        glClearColor(env->r0 >> 3, env->g0 >> 3, env->b0 >> 3, 31);
    }
    return env;
}

DISPENV *PutDispEnv(DISPENV *env) {
    return env;
}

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
    (void)r;
    p->tag = 0x02000000u;
    p->code[0] = 0xE3000000u;
    p->code[1] = 0xE4000000u;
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
void *VSyncCallback(void (*f)(void)) {
    void (*prev)(void) = s_vsync_cb;
    s_vsync_cb = f;
    return (void *)prev;
}
long SetVideoMode(long mode) { long prev = s_video_mode; s_video_mode = (int32_t)mode; return prev; }
int GetVideoMode(void) { return (int)s_video_mode; }

unsigned short GetTPage(int tp, int abr, int x, int y) {
    return (unsigned short)(((tp & 3) << 7) | ((abr & 3) << 5) | ((y & 0x100) >> 4) | ((x & 0x3FF) >> 6));
}
unsigned short GetClut(int x, int y) {
    return (unsigned short)(((y & 0x1FF) << 6) | ((x >> 4) & 0x3F));
}
void FntLoad(int tx, int ty) { (void)tx; (void)ty; }
int FntOpen(int x, int y, int w, int h, int isbg, int n) { (void)x;(void)y;(void)w;(void)h;(void)isbg;(void)n; return 0; }
int FntPrint(int id, const char *fmt, ...) { (void)id; (void)fmt; return 0; }
unsigned long *FntFlush(int id) { (void)id; return NULL; }
