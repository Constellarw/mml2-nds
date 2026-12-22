/* Integer-only ARM9 ITCM/DTCM PS1 GTE implementation for MML2-NDS.
 * Replaces Elysium's software-float geometry_math.c (PushPrecisePoint / preciseFacing)
 * with zero float/double math and DTCM-resident register file + reciprocal table. */

#include <stdint.h>
#include <stddef.h>

#include "nds_sdk.h"
#include "ps1_library/geometry_math.h"
#include "ps1_library/library_math.h"

DTCM_BSS GeometryMath g_geometry;

enum {
    kMac0Negative   = 1u << 15,
    kMac0Positive   = 1u << 16,
    kDivideOverflow = 1u << 17,
    kDepthLimited   = 1u << 18,
    kScreenYLimited = 1u << 13,
    kScreenXLimited = 1u << 14,
    kIr0Limited     = 1u << 12,
    kErrorBits      = 0x7F87E000u,
};

DTCM_DATA static const uint8_t s_unr_table[257] = {
    255, 253, 251, 249, 247, 245, 243, 241, 239, 238, 236, 234, 232, 230, 228, 227,
    225, 223, 221, 220, 218, 216, 214, 213, 211, 209, 208, 206, 205, 203, 201, 200,
    198, 197, 195, 193, 192, 190, 189, 187, 186, 184, 183, 181, 180, 178, 177, 176,
    174, 173, 171, 170, 169, 167, 166, 164, 163, 162, 160, 159, 158, 156, 155, 154,
    153, 151, 150, 149, 148, 146, 145, 144, 143, 141, 140, 139, 138, 137, 135, 134,
    133, 132, 131, 130, 129, 127, 126, 125, 124, 123, 122, 121, 120, 119, 117, 116,
    115, 114, 113, 112, 111, 110, 109, 108, 107, 106, 105, 104, 103, 102, 101, 100,
     99,  98,  97,  96,  95,  94,  93,  93,  92,  91,  90,  89,  88,  87,  86,  85,
     84,  83,  83,  82,  81,  80,  79,  78,  77,  77,  76,  75,  74,  73,  72,  72,
     71,  70,  69,  68,  67,  67,  66,  65,  64,  63,  63,  62,  61,  60,  60,  59,
     58,  57,  57,  56,  55,  54,  54,  53,  52,  51,  51,  50,  49,  49,  48,  47,
     46,  46,  45,  44,  44,  43,  42,  42,  41,  40,  40,  39,  38,  38,  37,  36,
     36,  35,  34,  34,  33,  32,  32,  31,  30,  30,  29,  29,  28,  27,  27,  26,
     25,  25,  24,  24,  23,  22,  22,  21,  21,  20,  20,  19,  18,  18,  17,  17,
     16,  15,  15,  14,  14,  13,  13,  12,  12,  11,  10,  10,   9,   9,   8,   8,
      7,   7,   6,   6,   5,   5,   4,   4,   3,   3,   2,   2,   1,   1,   0,   0,
      0,
};

static inline uint32_t fast_unr_div(uint32_t h, uint32_t depth) {
    int shift = __builtin_clz(depth) - 16;
    uint32_t n = h << shift;
    uint32_t d = depth << shift;
    uint32_t u = s_unr_table[(d - 0x7FC0u) >> 7] + 0x101u;
    d = (0x2000080u - d * u) >> 8;
    d = (0x0000080u + d * u) >> 8;
    n = (uint32_t)(((uint64_t)n * d + 0x8000u) >> 16);
    return n > 0x1FFFFu ? 0x1FFFFu : n;
}

static inline int64_t mac44(int index, int64_t value) {
    if (value > 0x7FFFFFFFFFFLL) {
        g_geometry.flag |= 1u << (31 - index);
        value = (int64_t)((uint64_t)value << 20) >> 20;
    } else if (value < -0x80000000000LL) {
        g_geometry.flag |= 1u << (28 - index);
        value = (int64_t)((uint64_t)value << 20) >> 20;
    }
    return value;
}

static inline void set_mac(int index, int64_t value, int shift) {
    if (value > 0x7FFFFFFFFFFLL) {
        g_geometry.flag |= 1u << (31 - index);
    } else if (value < -0x80000000000LL) {
        g_geometry.flag |= 1u << (28 - index);
    }
    g_geometry.mac[index] = (int32_t)(value >> shift);
}

static inline void set_mac0(int64_t value) {
    if (value > 0x7FFFFFFFLL) {
        g_geometry.flag |= kMac0Positive;
    } else if (value < -0x80000000LL) {
        g_geometry.flag |= kMac0Negative;
    }
    g_geometry.mac[0] = (int32_t)value;
}

static inline void set_ir(int index, int32_t value) {
    if (value < -0x8000) {
        value = -0x8000;
        g_geometry.flag |= 1u << (25 - index);
    } else if (value > 0x7FFF) {
        value = 0x7FFF;
        g_geometry.flag |= 1u << (25 - index);
    }
    g_geometry.ir[index] = (int16_t)value;
}

static inline void finish_flag(void) {
    if (g_geometry.flag & kErrorBits) {
        g_geometry.flag |= 0x80000000u;
    }
}

ITCM_CODE static int32_t rotate_project_vec(const int16_t *v) {
    const int32_t v0 = v[0], v1 = v[1], v2 = v[2];
    const int32_t tx = g_geometry.tr[0], ty = g_geometry.tr[1], tz = g_geometry.tr[2];
    int32_t m1, m2, m3;
    /* Fast 32-bit path: if |tr| < 65536 and |v| < 8192, (tr<<12) + 3*(rt*v) cannot overflow int32 */
    if (((uint32_t)(tx + 0x10000) | (uint32_t)(ty + 0x10000) | (uint32_t)(tz + 0x10000)) < 0x20000u &&
        ((uint32_t)(v0 + 0x2000) | (uint32_t)(v1 + 0x2000) | (uint32_t)(v2 + 0x2000)) < 0x4000u) {
        m1 = ((tx << 12) + g_geometry.rt[0][0] * v0 + g_geometry.rt[0][1] * v1 + g_geometry.rt[0][2] * v2) >> 12;
        m2 = ((ty << 12) + g_geometry.rt[1][0] * v0 + g_geometry.rt[1][1] * v1 + g_geometry.rt[1][2] * v2) >> 12;
        m3 = ((tz << 12) + g_geometry.rt[2][0] * v0 + g_geometry.rt[2][1] * v1 + g_geometry.rt[2][2] * v2) >> 12;
        g_geometry.mac[1] = m1;
        g_geometry.mac[2] = m2;
        g_geometry.mac[3] = m3;
    } else {
        int64_t s0 = ((int64_t)tx << 12) + (int64_t)g_geometry.rt[0][0] * v0 + (int64_t)g_geometry.rt[0][1] * v1 + (int64_t)g_geometry.rt[0][2] * v2;
        int64_t s1 = ((int64_t)ty << 12) + (int64_t)g_geometry.rt[1][0] * v0 + (int64_t)g_geometry.rt[1][1] * v1 + (int64_t)g_geometry.rt[1][2] * v2;
        int64_t s2 = ((int64_t)tz << 12) + (int64_t)g_geometry.rt[2][0] * v0 + (int64_t)g_geometry.rt[2][1] * v1 + (int64_t)g_geometry.rt[2][2] * v2;
        set_mac(1, s0, 12);
        set_mac(2, s1, 12);
        set_mac(3, s2, 12);
        m1 = g_geometry.mac[1];
        m2 = g_geometry.mac[2];
        m3 = g_geometry.mac[3];
    }
    set_ir(1, m1);
    set_ir(2, m2);
    set_ir(3, m3);
    return m3;
}

ITCM_CODE static void project_one(const int16_t *v, int last) {
    int32_t z = rotate_project_vec(v);
    g_geometry.sz[0] = g_geometry.sz[1];
    g_geometry.sz[1] = g_geometry.sz[2];
    g_geometry.sz[2] = g_geometry.sz[3];
    uint16_t sz3;
    if ((uint32_t)z > 0xFFFFu) {
        g_geometry.flag |= kDepthLimited;
        sz3 = z < 0 ? 0u : 0xFFFFu;
    } else {
        sz3 = (uint16_t)z;
    }
    g_geometry.sz[3] = sz3;

    uint32_t n;
    if ((uint32_t)g_geometry.h < (uint32_t)sz3 * 2u) {
        n = fast_unr_div(g_geometry.h, sz3);
    } else {
        n = 0x1FFFFu;
        g_geometry.flag |= kDivideOverflow;
    }

    int32_t ir1 = g_geometry.ir[1], ir2 = g_geometry.ir[2];
    int32_t x, y;
    if (n < 0x10000u && ((uint32_t)(ir1 + 0x4000) | (uint32_t)(ir2 + 0x4000)) < 0x8000u) {
        int32_t sx32 = (int32_t)n * ir1 + g_geometry.ofx;
        int32_t sy32 = (int32_t)n * ir2 + g_geometry.ofy;
        g_geometry.mac[0] = sy32;
        x = sx32 >> 16;
        y = sy32 >> 16;
    } else {
        int64_t screen = (int64_t)(int32_t)n * ir1 + g_geometry.ofx;
        set_mac0(screen);
        x = (int32_t)(screen >> 16);
        screen = (int64_t)(int32_t)n * ir2 + g_geometry.ofy;
        set_mac0(screen);
        y = (int32_t)(screen >> 16);
    }
    if (x < -0x400) { x = -0x400; g_geometry.flag |= kScreenXLimited; }
    else if (x > 0x3FF) { x = 0x3FF; g_geometry.flag |= kScreenXLimited; }
    if (y < -0x400) { y = -0x400; g_geometry.flag |= kScreenYLimited; }
    else if (y > 0x3FF) { y = 0x3FF; g_geometry.flag |= kScreenYLimited; }

    g_geometry.sxy[0] = g_geometry.sxy[1];
    g_geometry.sxy[1] = g_geometry.sxy[2];
    g_geometry.sxy[2] = (uint32_t)(uint16_t)x | ((uint32_t)(uint16_t)y << 16);

    if (last) {
        int64_t cue = (int64_t)(int32_t)n * g_geometry.dqa + g_geometry.dqb;
        set_mac0(cue);
        int32_t ir0 = (int32_t)(cue >> 12);
        if (ir0 < 0) { ir0 = 0; g_geometry.flag |= kIr0Limited; }
        else if (ir0 > 0x1000) { ir0 = 0x1000; g_geometry.flag |= kIr0Limited; }
        g_geometry.ir[0] = (int16_t)ir0;
    }
}

ITCM_CODE void GeometryProjectPoint(void) {
    g_geometry.flag = 0;
    project_one(g_geometry.v[0], 1);
    finish_flag();
}

ITCM_CODE void GeometryProjectPoints(void) {
    g_geometry.flag = 0;
    project_one(g_geometry.v[0], 0);
    project_one(g_geometry.v[1], 0);
    project_one(g_geometry.v[2], 1);
    finish_flag();
}

ITCM_CODE void GeometryFacing(void) {
    int32_t x0 = (int16_t)g_geometry.sxy[0];
    int32_t y0 = (int16_t)(g_geometry.sxy[0] >> 16);
    int32_t x1 = (int16_t)g_geometry.sxy[1];
    int32_t y1 = (int16_t)(g_geometry.sxy[1] >> 16);
    int32_t x2 = (int16_t)g_geometry.sxy[2];
    int32_t y2 = (int16_t)(g_geometry.sxy[2] >> 16);
    g_geometry.flag = 0;
    /* sxy coords are clamped to [-1024, 1023], so |area| <= 6.3M, never overflows int32 */
    g_geometry.mac[0] = x0 * (y1 - y2) + x1 * (y2 - y0) + x2 * (y0 - y1);
}

static inline void set_otz(int64_t sum) {
    int64_t o = sum >> 12;
    if (o < 0 || o > 0xFFFF) {
        o = o < 0 ? 0 : 0xFFFF;
        g_geometry.flag |= kDepthLimited;
    }
    /* NDS uses the 0x1000-entry PS1 ordering table (SceneDepths() == 0x1000).
     * Clamp otz to 0x0FFF so far polygons cannot write past g_orderingTableBuffers
     * and corrupt adjacent BSS (e.g. g_stageVoiceClips / g_messageBoxes in St:02). */
    if (o > 0x0FFF) {
        o = 0x0FFF;
    }
    g_geometry.otz = (uint16_t)o;
}

ITCM_CODE void GeometryAverageDepth3(void) {
    int32_t zsum = (int32_t)(g_geometry.sz[1] + g_geometry.sz[2] + g_geometry.sz[3]);
    int32_t zsf = g_geometry.zsf3;
    g_geometry.flag = 0;
    if ((uint32_t)(zsf + 4096) < 8192u) {
        int32_t prod = zsf * zsum;
        g_geometry.mac[0] = prod;
        int32_t o = prod >> 12;
        if (o < 0) { o = 0; g_geometry.flag = kDepthLimited | 0x80000000u; }
        else if (o > 0x0FFF) { if (o > 0xFFFF) g_geometry.flag = kDepthLimited | 0x80000000u; o = 0x0FFF; }
        g_geometry.otz = (uint16_t)o;
        return;
    }
    int64_t sum = (int64_t)zsf * zsum;
    set_mac0(sum);
    set_otz(sum);
    finish_flag();
}

ITCM_CODE void GeometryAverageDepth4(void) {
    int32_t zsum = (int32_t)(g_geometry.sz[0] + g_geometry.sz[1] + g_geometry.sz[2] + g_geometry.sz[3]);
    int32_t zsf = g_geometry.zsf4;
    g_geometry.flag = 0;
    if ((uint32_t)(zsf + 4096) < 8192u) {
        int32_t prod = zsf * zsum;
        g_geometry.mac[0] = prod;
        int32_t o = prod >> 12;
        if (o < 0) { o = 0; g_geometry.flag = kDepthLimited | 0x80000000u; }
        else if (o > 0x0FFF) { if (o > 0xFFFF) g_geometry.flag = kDepthLimited | 0x80000000u; o = 0x0FFF; }
        g_geometry.otz = (uint16_t)o;
        return;
    }
    int64_t sum = (int64_t)zsf * zsum;
    set_mac0(sum);
    set_otz(sum);
    finish_flag();
}

ITCM_CODE void GeometryTransform(int vector, int translate, int shift) {
    const int16_t *src = (vector == 3) ? &g_geometry.ir[1] : g_geometry.v[vector];
    const int32_t in0 = src[0], in1 = src[1], in2 = src[2];
    g_geometry.flag = 0;
    const int32_t tx = translate ? g_geometry.tr[0] : 0;
    const int32_t ty = translate ? g_geometry.tr[1] : 0;
    const int32_t tz = translate ? g_geometry.tr[2] : 0;
    if (((uint32_t)(tx + 0x10000) | (uint32_t)(ty + 0x10000) | (uint32_t)(tz + 0x10000)) < 0x20000u &&
        ((uint32_t)(in0 + 0x2000) | (uint32_t)(in1 + 0x2000) | (uint32_t)(in2 + 0x2000)) < 0x4000u) {
        int32_t m1 = ((tx << 12) + g_geometry.rt[0][0] * in0 + g_geometry.rt[0][1] * in1 + g_geometry.rt[0][2] * in2) >> shift;
        int32_t m2 = ((ty << 12) + g_geometry.rt[1][0] * in0 + g_geometry.rt[1][1] * in1 + g_geometry.rt[1][2] * in2) >> shift;
        int32_t m3 = ((tz << 12) + g_geometry.rt[2][0] * in0 + g_geometry.rt[2][1] * in1 + g_geometry.rt[2][2] * in2) >> shift;
        g_geometry.mac[1] = m1; set_ir(1, m1);
        g_geometry.mac[2] = m2; set_ir(2, m2);
        g_geometry.mac[3] = m3; set_ir(3, m3);
        finish_flag();
        return;
    }
    for (int i = 0; i < 3; i++) {
        int64_t sum = translate ? ((int64_t)g_geometry.tr[i] << 12) : 0;
        sum = mac44(i + 1, sum + (int64_t)g_geometry.rt[i][0] * in0);
        sum = mac44(i + 1, sum + (int64_t)g_geometry.rt[i][1] * in1);
        sum = mac44(i + 1, sum + (int64_t)g_geometry.rt[i][2] * in2);
        set_mac(i + 1, sum, shift);
        set_ir(i + 1, g_geometry.mac[i + 1]);
    }
    finish_flag();
}

static inline void push_color(void) {
    uint32_t color = (uint32_t)g_geometry.rgbc[3] << 24;
    for (int i = 0; i < 3; i++) {
        int32_t ch = g_geometry.mac[i + 1] >> 4;
        if (ch < 0 || ch > 0xFF) {
            ch = ch < 0 ? 0 : 0xFF;
            g_geometry.flag |= 1u << (21 - i);
        }
        color |= (uint32_t)ch << (8 * i);
    }
    g_geometry.rgb[0] = g_geometry.rgb[1];
    g_geometry.rgb[1] = g_geometry.rgb[2];
    g_geometry.rgb[2] = color;
}

ITCM_CODE void GeometryFogColor(void) {
    g_geometry.flag = 0;
    int32_t ir0 = g_geometry.ir[0];
    uint32_t color = (uint32_t)g_geometry.rgbc[3] << 24;
    for (int i = 0; i < 3; i++) {
        int32_t base = (int32_t)g_geometry.rgbc[i] << 4;
        int32_t diff = g_geometry.fc[i] - base;
        if (diff < -0x8000) { diff = -0x8000; g_geometry.flag |= 1u << (24 - i); }
        else if (diff > 0x7FFF) { diff = 0x7FFF; g_geometry.flag |= 1u << (24 - i); }
        int32_t m = ((diff * ir0) >> 12) + base;
        g_geometry.mac[i + 1] = m;
        int32_t ir = m;
        if (ir < -0x8000) { ir = -0x8000; g_geometry.flag |= 1u << (24 - i); }
        else if (ir > 0x7FFF) { ir = 0x7FFF; g_geometry.flag |= 1u << (24 - i); }
        g_geometry.ir[i + 1] = (int16_t)ir;
        int32_t ch = m >> 4;
        if (ch < 0) { ch = 0; g_geometry.flag |= 1u << (21 - i); }
        else if (ch > 0xFF) { ch = 0xFF; g_geometry.flag |= 1u << (21 - i); }
        color |= (uint32_t)ch << (8 * i);
    }
    g_geometry.rgb[0] = g_geometry.rgb[1];
    g_geometry.rgb[1] = g_geometry.rgb[2];
    g_geometry.rgb[2] = color;
    finish_flag();
}

void GeometryScale(int shift) {
    g_geometry.flag = 0;
    for (int i = 0; i < 3; i++) {
        set_mac(i + 1, (int64_t)g_geometry.ir[0] * g_geometry.ir[i + 1], shift);
        set_ir(i + 1, g_geometry.mac[i + 1]);
    }
    push_color();
    finish_flag();
}

void GeometrySquare(int shift) {
    g_geometry.flag = 0;
    for (int i = 0; i < 3; i++) {
        set_mac(i + 1, (int64_t)g_geometry.ir[i + 1] * g_geometry.ir[i + 1], shift);
        set_ir(i + 1, g_geometry.mac[i + 1]);
    }
    finish_flag();
}

void GeometryCountLeadingBits(int32_t value) {
    uint32_t bits = value < 0 ? ~(uint32_t)value : (uint32_t)value;
    g_geometry.lzcr = (bits == 0u) ? 32u : (uint32_t)__builtin_clz(bits);
}

ITCM_CODE void GeometryLoadVector(int index, const void *vector) {
    const int16_t *in = (const int16_t *)vector;
    g_geometry.v[index][0] = in[0];
    g_geometry.v[index][1] = in[1];
    g_geometry.v[index][2] = in[2];
}

ITCM_CODE void GeometryLoadRotation(const void *matrix) {
    const int16_t *in = (const int16_t *)matrix;
    int16_t *dst = &g_geometry.rt[0][0];
    dst[0] = in[0]; dst[1] = in[1]; dst[2] = in[2];
    dst[3] = in[3]; dst[4] = in[4]; dst[5] = in[5];
    dst[6] = in[6]; dst[7] = in[7]; dst[8] = in[8];
}

ITCM_CODE void GeometryLoadTranslation(const void *vector) {
    const int32_t *in = (const int32_t *)vector;
    g_geometry.tr[0] = in[0];
    g_geometry.tr[1] = in[1];
    g_geometry.tr[2] = in[2];
}

ITCM_CODE void GeometryLoadScreenPoints(const uint32_t *first, const uint32_t *second, const uint32_t *third) {
    g_geometry.sxy[0] = *first;
    g_geometry.sxy[1] = *second;
    g_geometry.sxy[2] = *third;
}

ITCM_CODE void GeometryLoadColor(const void *color) {
    const uint8_t *in = (const uint8_t *)color;
    g_geometry.rgbc[0] = in[0];
    g_geometry.rgbc[1] = in[1];
    g_geometry.rgbc[2] = in[2];
    g_geometry.rgbc[3] = in[3];
}

void SetDQA(int iDqa) { g_geometry.dqa = (int16_t)iDqa; }
void SetDQB(int iDqb) { g_geometry.dqb = iDqb; }

void InitGeom(void) {
    g_geometry.zsf3 = 341;
    g_geometry.zsf4 = 256;
    g_geometry.h = 1000;
    g_geometry.dqa = -4194;
    g_geometry.dqb = 0x1400000;
    g_geometry.ofx = 0;
    g_geometry.ofy = 0;
    g_geometry.preciseFacing = 0;
}
