#pragma once
/* The 3D math of the PS1 library's gte_ macros, calculated natively with the geometry chip's results, its rounding,
   limits and flags (https://problemkaputt.de/psx-spx.htm). */
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GeometryMath {
    /* The data registers */
    int16_t v[3][3];  /* V0 to V2, x, y and z */
    uint8_t rgbc[4];  /* the color and the packet's command byte */
    uint16_t otz;     /* the average depth AVSZ3 and AVSZ4 give */
    int16_t ir[4];    /* IR0 to IR3 */
    uint32_t sxy[3];  /* the last 3 screen points, x in the low half and y in the high half, oldest first */
    uint16_t sz[4];   /* the last 4 depths, oldest first */
    uint32_t rgb[3];  /* the last 3 colors, oldest first */
    int32_t mac[4];   /* MAC0 to MAC3 */
    /* The control registers */
    int16_t rt[3][3]; /* the rotation */
    int32_t tr[3];    /* the translation */
    int32_t fc[3];    /* the far color */
    int32_t ofx, ofy; /* the screen offset, in 16.16 */
    uint16_t h;       /* the projection distance */
    int16_t dqa;      /* the depth cue's slope and base */
    int32_t dqb;
    int16_t zsf3, zsf4; /* AVSZ3's and AVSZ4's factors */
    uint32_t flag;
    uint32_t lzcr; /* what LZCS last counted */
    /* Where the last 3 screen points really lie, oldest first, with the fractions of a pixel and the distances that
       the chip's limits cut off. The chip itself keeps only whole pixels. */
    float screenX[3], screenY[3];
    float distance[3];
    /* With the 3D precision setting, NCLIP gives the area from where the corners really lie, cut toward 0, unless one
       lies behind the camera. Only the drawing reads it. */
    int preciseFacing;
} GeometryMath;

extern GeometryMath g_geometry;

/* Each screen point the game stores is noted with where it really lies, so precisely drawn shapes don't shake and can
   move between frames. A distance of 0 or less is behind the camera. */
void HookScreenPoint(const void *stored, uint32_t position, float x, float y, float distance);
/* Where the point stored at `at` in this frame really lies, 0 unless one was stored there and `at` still holds it. A
   point copied by CopyScreenPoint or loaded back into the chip keeps where it really lies. */
int StoredScreenPoint(const void *at, uint32_t position, float *x, float *y, float *distance);
void CopyScreenPoint(void *to, const void *from);
/* memcpy for a run of screen points, each keeping where it really lies */
void CopyScreenPoints(void *to, const void *from, size_t bytes);

/* The steps, by the library's names (RTPS, RTPT, NCLIP, AVSZ3, AVSZ4, MVMVA, DPCS, GPF, SQR, LZCS). The shift is 12
   for the steps that scale their results and 0 for the others. */
void GeometryProjectPoint(void);
void GeometryProjectPoints(void);
void GeometryFacing(void);
void GeometryAverageDepth3(void);
void GeometryAverageDepth4(void);
/* MVMVA with the rotation, on V0 (vector 0) or IR1 to IR3 (vector 3), adding TR when translate is set */
void GeometryTransform(int vector, int translate, int shift);
void GeometryFogColor(void);
void GeometryScale(int shift);
void GeometrySquare(int shift);
void GeometryCountLeadingBits(int32_t value);

/* The loads that read memory */
void GeometryLoadVector(int index, const void *vector);
void GeometryLoadRotation(const void *matrix);
void GeometryLoadTranslation(const void *vector);
void GeometryLoadColor(const void *color);
void GeometryLoadScreenPoints(const uint32_t *first, const uint32_t *second, const uint32_t *third);

#define gte_ldv0(r0) GeometryLoadVector(0, (r0))
#define gte_ldv1(r0) GeometryLoadVector(1, (r0))
#define gte_ldv2(r0) GeometryLoadVector(2, (r0))
#define gte_ldv01c(r0) (GeometryLoadVector(0, (r0)), GeometryLoadVector(1, (const uint8_t *)(r0) + 8))
#define gte_ldv3(r0, r1, r2) (GeometryLoadVector(0, (r0)), GeometryLoadVector(1, (r1)), GeometryLoadVector(2, (r2)))
#define gte_ldv3c(r0)                                                                                                  \
    (GeometryLoadVector(0, (r0)), GeometryLoadVector(1, (const uint8_t *)(r0) + 8),                                         \
     GeometryLoadVector(2, (const uint8_t *)(r0) + 16))
#define gte_ldrgb(r0) GeometryLoadColor(r0)
#define gte_lddp(r0) (g_geometry.ir[0] = (int16_t)(r0))
#define gte_ldclmv(r0)                                                                                                 \
    (g_geometry.ir[1] = ((const int16_t *)(r0))[0], g_geometry.ir[2] = ((const int16_t *)(r0))[3],                         \
     g_geometry.ir[3] = ((const int16_t *)(r0))[6])
#define gte_ldsxy3(r0, r1, r2) GeometryLoadScreenPoints(&(r0), &(r1), &(r2))
#define gte_ldsz3(r0, r1, r2)                                                                                          \
    (g_geometry.sz[1] = (uint16_t)(r0), g_geometry.sz[2] = (uint16_t)(r1), g_geometry.sz[3] = (uint16_t)(r2))
#define gte_ldsz4(r0, r1, r2, r3)                                                                                      \
    (g_geometry.sz[0] = (uint16_t)(r0), g_geometry.sz[1] = (uint16_t)(r1), g_geometry.sz[2] = (uint16_t)(r2),               \
     g_geometry.sz[3] = (uint16_t)(r3))
#define gte_ldlvl(r0)                                                                                                  \
    (g_geometry.ir[1] = (int16_t)((const int32_t *)(r0))[0], g_geometry.ir[2] = (int16_t)((const int32_t *)(r0))[1], \
     g_geometry.ir[3] = (int16_t)((const int32_t *)(r0))[2])
#define gte_ldsv(r0)                                                                                                   \
    (g_geometry.ir[1] = ((const int16_t *)(r0))[0], g_geometry.ir[2] = ((const int16_t *)(r0))[1],                     \
     g_geometry.ir[3] = ((const int16_t *)(r0))[2])
#define gte_ldlzc(r0) GeometryCountLeadingBits((int32_t)(r0))
#define gte_SetGeomOffset(r0, r1) (g_geometry.ofx = (int32_t)(r0) << 16, g_geometry.ofy = (int32_t)(r1) << 16)
#define gte_SetGeomScreen(r0) (g_geometry.h = (uint16_t)(r0))
#define gte_SetFarColor(r0, r1, r2)                                                                                    \
    (g_geometry.fc[0] = (int32_t)(r0) << 4, g_geometry.fc[1] = (int32_t)(r1) << 4, g_geometry.fc[2] = (int32_t)(r2) << 4)
#define gte_SetRotMatrix(r0) GeometryLoadRotation(r0)
/* A MATRIX keeps its translation after the 3 x 3 rotation and a halfword of padding */
#define gte_SetTransMatrix(r0) GeometryLoadTranslation((const uint8_t *)(r0) + 20)
#define gte_SetTransVector(r0) GeometryLoadTranslation(r0)

#define gte_rtps() GeometryProjectPoint()
#define gte_rtps_b() GeometryProjectPoint()
#define gte_rtpt() GeometryProjectPoints()
#define gte_rtpt_b() GeometryProjectPoints()
#define gte_nclip() GeometryFacing()
#define gte_nclip_b() GeometryFacing()
#define gte_avsz3() GeometryAverageDepth3()
#define gte_avsz3_b() GeometryAverageDepth3()
#define gte_avsz4() GeometryAverageDepth4()
#define gte_avsz4_b() GeometryAverageDepth4()
#define gte_rt() GeometryTransform(0, 1, 12)
#define gte_rtv0() GeometryTransform(0, 0, 12)
#define gte_rtv0tr() GeometryTransform(0, 1, 12)
#define gte_rtir() GeometryTransform(3, 0, 12)
#define gte_rtir_sf0() GeometryTransform(3, 0, 0)
#define gte_gpf0() GeometryScale(0)
#define gte_gpf12() GeometryScale(12)
#define gte_sqr0() GeometrySquare(0)
#define gte_dpcs() GeometryFogColor()
#define gte_dpcs_b() GeometryFogColor()

/* One of the last 3 screen points (0 the oldest) stored at `at` as whole pixels, and noted with where it really lies */
#define GEOMETRY_STORE_XY(at, which)                                                                                    \
    (*(uint32_t *)(at) = g_geometry.sxy[which],                                                                        \
     HookScreenPoint((at), g_geometry.sxy[which], g_geometry.screenX[which], g_geometry.screenY[which],              \
                       g_geometry.distance[which]))
#define gte_stsxy(r0) GEOMETRY_STORE_XY((r0), 2)
#define gte_stsxy0(r0) GEOMETRY_STORE_XY((r0), 0)
#define gte_stsxy1(r0) GEOMETRY_STORE_XY((r0), 1)
#define gte_stsxy01c(r0) (GEOMETRY_STORE_XY((uint32_t *)(r0), 0), GEOMETRY_STORE_XY((uint32_t *)(r0) + 1, 1))
#define gte_stsxy01(r0, r1) (GEOMETRY_STORE_XY((r0), 0), GEOMETRY_STORE_XY((r1), 1))
#define gte_stsxy3(r0, r1, r2) (GEOMETRY_STORE_XY((r0), 0), GEOMETRY_STORE_XY((r1), 1), GEOMETRY_STORE_XY((r2), 2))
#define GEOMETRY_STORE_XY3(r0, a, b, c)                                                                                 \
    (GEOMETRY_STORE_XY((uint8_t *)(r0) + (a), 0), GEOMETRY_STORE_XY((uint8_t *)(r0) + (b), 1),                         \
     GEOMETRY_STORE_XY((uint8_t *)(r0) + (c), 2))
#define gte_stsxy3c(r0) GEOMETRY_STORE_XY3(r0, 0, 4, 8)
/* The corners' places in a POLY_F3, POLY_G3, POLY_FT4, POLY_G4, POLY_GT3 and POLY_GT4 packet */
#define gte_stsxy3_f3(r0) GEOMETRY_STORE_XY3(r0, 8, 12, 16)
#define gte_stsxy3_g3(r0) GEOMETRY_STORE_XY3(r0, 8, 16, 24)
#define gte_stsxy3_ft4(r0) GEOMETRY_STORE_XY3(r0, 8, 16, 24)
#define gte_stsxy3_g4(r0) GEOMETRY_STORE_XY3(r0, 8, 16, 24)
#define gte_stsxy3_gt3(r0) GEOMETRY_STORE_XY3(r0, 8, 20, 32)
#define gte_stsxy3_gt4(r0) GEOMETRY_STORE_XY3(r0, 8, 20, 32)
#define gte_stopz(r0) (*(int32_t *)(r0) = g_geometry.mac[0])
#define gte_stotz(r0) (*(uint32_t *)(r0) = g_geometry.otz)
#define gte_stszotz(r0) (*(int32_t *)(r0) = g_geometry.sz[3] >> 2)
#define gte_stsz(r0) (*(uint32_t *)(r0) = g_geometry.sz[3])
#define gte_stsz3(r0, r1, r2)                                                                                          \
    (*(uint32_t *)(r0) = g_geometry.sz[1], *(uint32_t *)(r1) = g_geometry.sz[2], *(uint32_t *)(r2) = g_geometry.sz[3])
#define gte_stsz4(r0, r1, r2, r3)                                                                                      \
    (*(uint32_t *)(r0) = g_geometry.sz[0], *(uint32_t *)(r1) = g_geometry.sz[1], *(uint32_t *)(r2) = g_geometry.sz[2],      \
     *(uint32_t *)(r3) = g_geometry.sz[3])
#define gte_stsz3c(r0)                                                                                                 \
    (((uint32_t *)(r0))[0] = g_geometry.sz[1], ((uint32_t *)(r0))[1] = g_geometry.sz[2], ((uint32_t *)(r0))[2] = g_geometry.sz[3])
#define gte_stlvnl(r0)                                                                                                 \
    (((int32_t *)(r0))[0] = g_geometry.mac[1], ((int32_t *)(r0))[1] = g_geometry.mac[2], ((int32_t *)(r0))[2] = g_geometry.mac[3])
#define gte_stsv(r0)                                                                                                   \
    (((int16_t *)(r0))[0] = g_geometry.ir[1], ((int16_t *)(r0))[1] = g_geometry.ir[2], ((int16_t *)(r0))[2] = g_geometry.ir[3])
#define gte_stclmv(r0)                                                                                                 \
    (((int16_t *)(r0))[0] = g_geometry.ir[1], ((int16_t *)(r0))[3] = g_geometry.ir[2], ((int16_t *)(r0))[6] = g_geometry.ir[3])
#define gte_strgb(r0) (*(uint32_t *)(r0) = g_geometry.rgb[2])
#define gte_stflg(r0) (*(uint32_t *)(r0) = g_geometry.flag)
#define gte_stlzc(r0) (*(uint32_t *)(r0) = g_geometry.lzcr)


/* NDS_INLINE_GTE */
#ifdef __NDS__
static __inline__ void nds_gte_ldv(int idx, const void *p) {
    const int16_t *in = (const int16_t *)p;
    g_geometry.v[idx][0] = in[0];
    g_geometry.v[idx][1] = in[1];
    g_geometry.v[idx][2] = in[2];
}
static __inline__ void nds_gte_ldrgb(const void *p) {
    const uint8_t *in = (const uint8_t *)p;
    g_geometry.rgbc[0] = in[0]; g_geometry.rgbc[1] = in[1];
    g_geometry.rgbc[2] = in[2]; g_geometry.rgbc[3] = in[3];
}
static __inline__ void nds_gte_ldrot(const void *p) {
    const int16_t *in = (const int16_t *)p;
    int16_t *d = &g_geometry.rt[0][0];
    d[0]=in[0]; d[1]=in[1]; d[2]=in[2];
    d[3]=in[3]; d[4]=in[4]; d[5]=in[5];
    d[6]=in[6]; d[7]=in[7]; d[8]=in[8];
}
static __inline__ void nds_gte_ldtr(const void *p) {
    const int32_t *in = (const int32_t *)p;
    g_geometry.tr[0] = in[0]; g_geometry.tr[1] = in[1]; g_geometry.tr[2] = in[2];
}
static __inline__ void nds_gte_nclip(void) {
    uint32_t s0 = g_geometry.sxy[0], s1 = g_geometry.sxy[1], s2 = g_geometry.sxy[2];
    int32_t x0 = (int16_t)s0, y0 = (int16_t)(s0 >> 16);
    int32_t x1 = (int16_t)s1, y1 = (int16_t)(s1 >> 16);
    int32_t x2 = (int16_t)s2, y2 = (int16_t)(s2 >> 16);
    g_geometry.flag = 0;
    g_geometry.mac[0] = x0 * (y1 - y2) + x1 * (y2 - y0) + x2 * (y0 - y1);
}
static __inline__ void nds_copy_sp(void *to, const void *from) {
    *(uint32_t *)to = *(const uint32_t *)from;
}
#define CopyScreenPoint(to, from) nds_copy_sp((to), (from))
#undef GEOMETRY_STORE_XY
#define GEOMETRY_STORE_XY(at, which) (*(uint32_t *)(at) = g_geometry.sxy[which])
#undef gte_ldv0
#undef gte_ldv1
#undef gte_ldv2
#undef gte_ldv01c
#undef gte_ldv3
#undef gte_ldv3c
#undef gte_ldrgb
#undef gte_ldsxy3
#undef gte_SetRotMatrix
#undef gte_SetTransMatrix
#undef gte_SetTransVector
#undef gte_nclip
#undef gte_nclip_b
#define gte_ldv0(r0) nds_gte_ldv(0, (r0))
#define gte_ldv1(r0) nds_gte_ldv(1, (r0))
#define gte_ldv2(r0) nds_gte_ldv(2, (r0))
#define gte_ldv01c(r0) (nds_gte_ldv(0, (r0)), nds_gte_ldv(1, (const uint8_t *)(r0) + 8))
#define gte_ldv3(r0, r1, r2) (nds_gte_ldv(0, (r0)), nds_gte_ldv(1, (r1)), nds_gte_ldv(2, (r2)))
#define gte_ldv3c(r0) (nds_gte_ldv(0, (r0)), nds_gte_ldv(1, (const uint8_t *)(r0) + 8), nds_gte_ldv(2, (const uint8_t *)(r0) + 16))
#define gte_ldrgb(r0) nds_gte_ldrgb(r0)
#define gte_ldsxy3(r0, r1, r2) (g_geometry.sxy[0] = (uint32_t)(r0), g_geometry.sxy[1] = (uint32_t)(r1), g_geometry.sxy[2] = (uint32_t)(r2))
#define gte_SetRotMatrix(r0) nds_gte_ldrot(r0)
#define gte_SetTransMatrix(r0) nds_gte_ldtr((const uint8_t *)(r0) + 20)
#define gte_SetTransVector(r0) nds_gte_ldtr(r0)
#define gte_nclip() nds_gte_nclip()
#define gte_nclip_b() nds_gte_nclip()
#endif

#ifdef __cplusplus
}
#endif
