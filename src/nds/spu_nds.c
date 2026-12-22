#include "game_platform/game_prefix.h"
/* PS1 libspu / SPU-ADPCM + XA audio driver for MML2-NDS (DS mode: ARM9 67 MHz, 4 MB RAM).
 * Ported from MML1-NDS's proven DS hardware SPU driver:
 *   - Sparse 2 KiB SPU RAM pages with LRU eviction & voice pinning (fits comfortably in 4 MB DS RAM)
 *   - 24 PS1 ADPCM voices streamed to 14 DS hardware channels (0..13) via async FIFO (zero ARM9 stall)
 *   - Exact PS1 SPU-ADPCM 4-bit block decoder + PS1 ADSR envelope stepped by 200 Hz Timer 1 IRQ
 *   - DS hardware channels 14 & 15 dedicated to CD-XA voice/music streaming (mono or stereo)
 *   - Main-thread 416.67 Hz accumulator driving MML2's native UpdateSequencePlayback() for BGM */
#include "nds_port.h"
#include "nds_sdk.h"
#include "ps1_libspu.h"
#include "audio_hardware.h"
#include "audio_voice_settings.h"
#include "audio_sequence_timer.h"

#include <nds.h>
#include <nds/fifomessages.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define SPU_RAM_SIZE    (512u * 1024u)
#define SPU_VOICES      24
#define SPU_PITCH_MAX   0x3FFFu

#define PAGE_SHIFT      11u
#define PAGE_SIZE       (1u << PAGE_SHIFT)
#define PAGE_COUNT      (SPU_RAM_SIZE >> PAGE_SHIFT)
#define HEAP_RESERVE    (160u * 1024u)  /* keep >=192 KB free heap so overlays/disc loads never OOM on 4 MB DS */
#define DS_SPU_BUDGET   (384u * 1024u)  /* max resident SPU RAM in 4 MB DS mode (160 x 2 KiB pages) */

#define VOICE_CHANNELS  8              /* DS channels 0..13 for SPU voices; 14..15 for XA */
#define RING            1024u            /* samples per voice ring (14 * 512 * 2 = 14 KB) */
#define TICK_HZ         60u
#define XA_RING         4096u           /* per-side XA ring (2 * 4096 * 2 = 16 KB; 433 ms mono @ 18.9 kHz) */
#define XA_LEAD         1800u           /* ~95 ms pre-buffer before starting XA channels */
#define XA_REFILL       1024u
#define CLK             BUS_CLOCK

enum {
    PHASE_OFF     = 0,
    PHASE_ATTACK  = 1,
    PHASE_DECAY   = 2,
    PHASE_SUSTAIN = 3,
    PHASE_RELEASE = 4
};

uint32_t g_nds_spu_kon = 0;
uint32_t g_nds_spu_drops = 0;
uint32_t g_nds_bgm_kon = 0, g_nds_sfx_kon = 0;
uint32_t g_nds_bgm_maxv = 0, g_nds_bgm_maxp = 0;
uint32_t g_nds_bgm_addr = 0, g_nds_bgm_rate = 0;
uint32_t g_nds_spu_pages = 0;
uint32_t g_nds_xa_sectors = 0;

/* ---- Sparse 2 KiB SPU RAM pages with LRU eviction ---- */
static uint8_t  *s_page[PAGE_COUNT];
static uint32_t  s_page_stamp[PAGE_COUNT];
static uint32_t  s_page_bytes = 0;
static uint32_t  s_stamp = 0;
static uint32_t  s_transfer_addr = 0;

typedef struct {
    int16_t  vol_l, vol_r;
    uint16_t pitch;
    uint32_t start_addr;
    uint32_t loop_addr;
    uint16_t adsr1, adsr2;
    uint8_t  keyed;
    int8_t   ch;
    uint16_t pin_lo, pin_hi;
    uint8_t  ended;
    uint8_t  reverb;
    uint8_t  phase;
    int32_t  env;
    uint32_t env_ctr;
    uint32_t cur, repeat;
    int32_t  old, older;
    int16_t  dec[28];
    uint8_t  dec_i;
    uint32_t rate;
    uint32_t period;
    uint32_t inv_period;
    uint32_t wpos, rpos, rrem;
    uint32_t end_pos;
    uint8_t  hw_vol, hw_pan;
} Voice;

static Voice    s_v[SPU_VOICES];
static int16_t  s_ring[VOICE_CHANNELS][RING] __attribute__((aligned(32)));
static int8_t   s_ch_owner[VOICE_CHANNELS];
static int16_t  s_main_l = 0x3FFF, s_main_r = 0x3FFF;
static uint32_t s_last_clk = 0;
static uint32_t s_seq_last_clk = 0;
static uint32_t s_seq_rem = 0;
static uint8_t  s_inited = 0;
static uint8_t  s_seq_timer_enabled = 0;

/* ---- XA ring state (DS channels 14 & 15) ---- */
static int16_t  s_xa[2][XA_RING] __attribute__((aligned(32)));
static uint32_t s_xa_w = 0, s_xa_r = 0, s_xa_rrem = 0;
static uint32_t s_xa_rate = 18900u;
static uint32_t s_xa_idle = 0;
static uint8_t  s_xa_on = 0;
static uint8_t  s_xa_mono = 1;
static uint8_t  s_xa_vol = 96;
static int32_t  s_xa_half_l = 0, s_xa_half_r = 0;
static uint8_t  s_xa_half_odd = 0;
#define XA_LEN (s_xa_mono ? (2u * XA_RING) : XA_RING)
#define XA_M   ((int16_t *)s_xa)

/* ---- Async FIFO sound start (never blocks ARM9 waiting for ARM7 reply) ---- */
static void play_async_vp(int ch, const void *data, uint32_t bytes, uint16_t freq, uint8_t vol, uint8_t pan) {
    FifoMessage msg;
    msg.type = SOUND_PLAY_MESSAGE;
    msg.SoundPlay.data = data;
    msg.SoundPlay.dataSize = bytes >> 2;
    msg.SoundPlay.loopPoint = 0;
    msg.SoundPlay.freq = freq;
    msg.SoundPlay.volume = vol;
    msg.SoundPlay.pan = pan;
    msg.SoundPlay.loop = true;
    msg.SoundPlay.format = SoundFormat_16Bit;
    msg.SoundPlay.channel = (int8_t)ch;
    int ime = enterCriticalSection();
    { int ime = enterCriticalSection(); while (fifoCheckValue32(FIFO_SOUND)) (void)fifoGetValue32(FIFO_SOUND); leaveCriticalSection(ime); }
    fifoSendDatamsg(FIFO_SOUND, sizeof(msg), (uint8_t *)&msg);
    leaveCriticalSection(ime);
}

static inline void voice_set_rate(Voice *v, uint32_t rate) {
    v->rate = rate;
    uint32_t per = rate ? (2u * (0x1000000u / rate)) : 0x1000000u;
    if (per == 0u) per = 1u;
    v->period = per;
    v->inv_period = (uint32_t)(((1ULL << 32) + (uint64_t)per - 1ULL) / (uint64_t)per);
}

static inline uint32_t hw_period(uint32_t rate) {
    return rate ? (2u * (0x1000000u / rate)) : 0x1000000u;
}

/* ---- Sparse SPU RAM helpers ---- */
static int page_pinned(uint32_t p) {
    for (int i = 0; i < SPU_VOICES; i++) {
        if (s_v[i].keyed && p >= s_v[i].pin_lo && p <= s_v[i].pin_hi) return 1;
    }
    return 0;
}

static int evict_one_page(void) {
    int best = -1;
    uint32_t best_stamp = 0xFFFFFFFFu;
    for (uint32_t p = 0; p < PAGE_COUNT; p++) {
        if (!s_page[p] || page_pinned(p)) continue;
        if (s_page_stamp[p] < best_stamp) {
            best_stamp = s_page_stamp[p];
            best = (int)p;
        }
    }
    if (best < 0) return 0;
    int ime = enterCriticalSection();
    uint8_t *ptr = s_page[best];
    s_page[best] = NULL;
    s_page_bytes -= PAGE_SIZE;
    g_nds_spu_pages = s_page_bytes >> PAGE_SHIFT;
    leaveCriticalSection(ime);
    free(ptr);
    return 1;
}

void nds_spu_reclaim(uint32_t min_free_bytes) {
    while (nds_free_heap_bytes() < min_free_bytes) {
        if (!evict_one_page()) break;
    }
}

static uint8_t *spu_page_alloc(uint32_t p) {
    if (p >= PAGE_COUNT) return NULL;
    if (s_page[p]) {
        s_page_stamp[p] = ++s_stamp;
        return s_page[p];
    }
    while (s_page_bytes + PAGE_SIZE > DS_SPU_BUDGET || nds_free_heap_bytes() < HEAP_RESERVE + PAGE_SIZE) {
        if (!evict_one_page()) break;
    }
    if (nds_free_heap_bytes() < HEAP_RESERVE) return NULL;
    uint8_t *buf = (uint8_t *)calloc(1, PAGE_SIZE);
    if (!buf) {
        if (evict_one_page()) buf = (uint8_t *)calloc(1, PAGE_SIZE);
        if (!buf) return NULL;
    }
    int ime = enterCriticalSection();
    s_page[p] = buf;
    s_page_stamp[p] = ++s_stamp;
    s_page_bytes += PAGE_SIZE;
    g_nds_spu_pages = s_page_bytes >> PAGE_SHIFT;
    leaveCriticalSection(ime);
    return buf;
}

static void spu_ram_write(uint32_t addr, const void *src, uint32_t bytes) {
    const uint8_t *in = (const uint8_t *)src;
    if (!in || bytes == 0) return;
    addr &= (SPU_RAM_SIZE - 1u);
    while (bytes > 0) {
        uint32_t p = addr >> PAGE_SHIFT;
        uint32_t off = addr & (PAGE_SIZE - 1u);
        uint32_t chunk = PAGE_SIZE - off;
        if (chunk > bytes) chunk = bytes;
        /* Skip all-zero chunks if page isn't allocated yet */
        if (!s_page[p]) {
            uint32_t nz = 0;
            for (uint32_t i = 0; i < chunk; i++) {
                if (in[i]) { nz = 1; break; }
            }
            if (!nz) {
                addr = (addr + chunk) & (SPU_RAM_SIZE - 1u);
                in += chunk;
                bytes -= chunk;
                continue;
            }
        }
        uint8_t *pg = spu_page_alloc(p);
        if (pg) memcpy(pg + off, in, chunk);
        addr = (addr + chunk) & (SPU_RAM_SIZE - 1u);
        in += chunk;
        bytes -= chunk;
    }
}

static inline void spu_read_block16(uint32_t addr, uint8_t out[16]) {
    addr &= (SPU_RAM_SIZE - 1u);
    uint32_t p = addr >> PAGE_SHIFT;
    uint32_t off = addr & (PAGE_SIZE - 1u);
    const uint8_t *pg = s_page[p];
    if (pg && off <= PAGE_SIZE - 16u) {
        memcpy(out, pg + off, 16);
    } else if (pg) {
        uint32_t first = PAGE_SIZE - off;
        memcpy(out, pg + off, first);
        const uint8_t *pg2 = s_page[(p + 1u) & (PAGE_COUNT - 1u)];
        if (pg2) memcpy(out + first, pg2, 16u - first);
        else     memset(out + first, 0, 16u - first);
    } else {
        memset(out, 0, 16);
    }
}

/* ---- PS1 SPU-ADPCM 4-bit block decoder ---- */
static DTCM_DATA const int16_t k_f0[5] = { 0, 60, 115, 98, 122 };
static DTCM_DATA const int16_t k_f1[5] = { 0,  0, -52, -55, -60 };

static inline int32_t clamp16(int32_t x) {
    if ((int32_t)(int16_t)x != x) return (x < 0) ? -32768 : 32767;
    return x;
}

static ITCM_CODE void decode_block_to(Voice *v, int16_t *dst) {
    uint8_t blk_buf[16];
    const uint8_t *blk;
    uint32_t cur = v->cur & (SPU_RAM_SIZE - 1u);
    uint32_t pg_idx = cur >> PAGE_SHIFT;
    uint32_t pg_off = cur & (PAGE_SIZE - 1u);
    const uint8_t *pg = s_page[pg_idx];
    if (pg && pg_off <= PAGE_SIZE - 16u) {
        blk = pg + pg_off;
    } else {
        spu_read_block16(cur, blk_buf);
        blk = blk_buf;
    }
    uint32_t hdr = blk[0];
    uint32_t shift = hdr & 0x0Fu;
    if (shift > 12u) shift = 9u;
    uint32_t filt = (hdr >> 4) & 0x07u;
    if (filt > 4u) filt = 4u;
    uint8_t flags = blk[1];
    int32_t old = v->old;
    int32_t older = v->older;

    if (flags & 0x04u) v->repeat = cur;

    const uint32_t rshift = 16u + shift;
    const uint8_t *p = blk + 2;
    if (((uintptr_t)dst & 3u) == 0u) {
        uint32_t *d32 = (uint32_t *)dst;
        if (filt == 0u) {
            for (int i = 0; i < 14; i++) {
                uint32_t b = p[i];
                int32_t o0 = ((int32_t)(b << 28)) >> rshift;
                int32_t o1 = ((int32_t)((b & 0xF0u) << 24)) >> rshift;
                d32[i] = ((uint32_t)(uint16_t)o0) | ((uint32_t)(uint16_t)o1 << 16);
                older = o0; old = o1;
            }
        } else if (filt == 1u) {
            for (int i = 0; i < 14; i++) {
                uint32_t b = p[i];
                int32_t s0 = ((int32_t)(b << 28)) >> rshift;
                int32_t o0 = clamp16(s0 + ((old * 60 + 32) >> 6));
                int32_t s1 = ((int32_t)((b & 0xF0u) << 24)) >> rshift;
                int32_t o1 = clamp16(s1 + ((o0 * 60 + 32) >> 6));
                d32[i] = ((uint32_t)(uint16_t)o0) | ((uint32_t)(uint16_t)o1 << 16);
                older = o0; old = o1;
            }
        } else {
            int32_t f0 = k_f0[filt];
            int32_t f1 = k_f1[filt];
            for (int i = 0; i < 14; i++) {
                uint32_t b = p[i];
                int32_t s0 = ((int32_t)(b << 28)) >> rshift;
                int32_t o0 = clamp16(s0 + ((old * f0 + older * f1 + 32) >> 6));
                int32_t s1 = ((int32_t)((b & 0xF0u) << 24)) >> rshift;
                int32_t o1 = clamp16(s1 + ((o0 * f0 + old * f1 + 32) >> 6));
                d32[i] = ((uint32_t)(uint16_t)o0) | ((uint32_t)(uint16_t)o1 << 16);
                older = o0; old = o1;
            }
        }
    } else {
        int32_t f0 = k_f0[filt];
        int32_t f1 = k_f1[filt];
        for (int i = 0; i < 14; i++) {
            uint32_t b = p[i];
            int32_t s0 = ((int32_t)(b << 28)) >> rshift;
            int32_t o0 = clamp16(s0 + ((old * f0 + older * f1 + 32) >> 6));
            older = old; old = o0;
            dst[i * 2] = (int16_t)o0;
            int32_t s1 = ((int32_t)((b & 0xF0u) << 24)) >> rshift;
            int32_t o1 = clamp16(s1 + ((old * f0 + older * f1 + 32) >> 6));
            older = old; old = o1;
            dst[i * 2 + 1] = (int16_t)o1;
        }
    }
    v->old = old;
    v->older = older;

    if (flags & 0x01u) {
        if (flags & 0x02u) {
            v->cur = v->repeat & (SPU_RAM_SIZE - 1u);
        } else {
            v->ended = 1;
            v->cur = (cur + 16u) & (SPU_RAM_SIZE - 1u);
        }
    } else {
        v->cur = (cur + 16u) & (SPU_RAM_SIZE - 1u);
    }
}

static ITCM_CODE void decode_block(Voice *v) {
    decode_block_to(v, v->dec);
    v->dec_i = 0;
}

/* ---- PS1 ADSR envelope ---- */
static inline void env_params(const Voice *v, int *exp, int *dec, uint32_t *shift, int32_t *step) {
    uint16_t a1 = v->adsr1, a2 = v->adsr2;
    switch (v->phase) {
    case PHASE_ATTACK:
        *exp = (a1 >> 15) & 1; *dec = 0; *shift = (a1 >> 10) & 31u;
        *step = 7 - (int32_t)((a1 >> 8) & 3u);
        break;
    case PHASE_DECAY:
        *exp = 1; *dec = 1; *shift = (a1 >> 4) & 15u; *step = -8;
        break;
    case PHASE_SUSTAIN:
        *exp = (a2 >> 15) & 1; *dec = (a2 >> 14) & 1; *shift = (a2 >> 8) & 31u;
        *step = *dec ? -8 + (int32_t)((a2 >> 6) & 3u) : 7 - (int32_t)((a2 >> 6) & 3u);
        break;
    default: /* RELEASE */
        *exp = (a2 >> 5) & 1; *dec = 1; *shift = a2 & 31u; *step = -8;
        break;
    }
}

static ITCM_CODE void env_run(Voice *v, uint32_t n) {
    /* O(1) per phase transition: power-of-2 period shift (zero uidiv in common path) */
    int guard = 4;
    while (n && v->phase != PHASE_OFF && guard--) {
        int exp, dec;
        uint32_t shift, pshift, period;
        int32_t step;
        int32_t sus = (int32_t)(((v->adsr1 & 15u) + 1u) << 11);
        env_params(v, &exp, &dec, &shift, &step);
        if (v->phase == PHASE_SUSTAIN && ((!dec && v->env >= 0x7FFF) || (dec && v->env <= 0))) {
            return;
        }
        pshift = (shift > 11u) ? (shift - 11u) : 0u;
        step = (shift < 11u) ? (step << (11u - shift)) : step;
        if (exp && !dec && v->env > 0x6000) pshift += 2u;
        if (pshift > 24u) pshift = 24u;
        period = 1u << pshift;
        if (exp && dec) {
            step = (step * v->env) >> 15;
            if (step == 0) step = -1;
        }
        uint32_t total = v->env_ctr + n;
        if (total < period) {
            v->env_ctr = total;
            return;
        }
        uint32_t ticks = total >> pshift;
        v->env_ctr = total & (period - 1u);
        n = 0;

        int32_t target = dec ? ((v->phase == PHASE_DECAY) ? sus : 0) : 0x7FFF;
        int32_t dist = dec ? (v->env - target) : (target - v->env);
        int32_t mag = dec ? -step : step;
        if (mag <= 0) return;

        if (dist > 0 && (uint64_t)ticks * (uint32_t)mag < (uint32_t)dist) {
            v->env += step * (int32_t)ticks;
            if (v->env > 0x7FFF) v->env = 0x7FFF;
            if (v->env < 0) v->env = 0;
        } else {
            uint32_t need = (dist > 0) ? (uint32_t)((dist + mag - 1) / mag) : 0u;
            v->env = target;
            uint32_t rem_ticks = (ticks > need) ? (ticks - need) : 0u;
            n = (rem_ticks << pshift) + v->env_ctr;
            v->env_ctr = 0;
            if (v->phase == PHASE_ATTACK)       v->phase = PHASE_DECAY;
            else if (v->phase == PHASE_DECAY)   v->phase = PHASE_SUSTAIN;
            else if (v->phase == PHASE_RELEASE) v->phase = PHASE_OFF;
        }
    }
}

/* ---- Volume / pitch / ring helpers ---- */
static inline int32_t vol_mag(int16_t r) {
    int32_t v = (int32_t)r;
    if (v < 0) v = -v;
    if (v > 0x3FFF) v = 0x3FFF;
    return v << 1; /* 0..0x7FFE */
}

static inline uint32_t pitch_rate(uint16_t pitch) {
    uint32_t p = (pitch > SPU_PITCH_MAX) ? SPU_PITCH_MAX : pitch;
    uint32_t hz = (p * 44100u) >> 12;
    if (hz < 100u) hz = 100u;
    if (hz > 65000u) hz = 65000u;
    return hz;
}

static ITCM_CODE void hw_levels(const Voice *v, uint8_t *vol, uint8_t *pan) {
    int32_t l = (vol_mag(v->vol_l) * v->env) >> 15;
    int32_t r = (vol_mag(v->vol_r) * v->env) >> 15;
    l = (l * vol_mag(s_main_l)) >> 15;
    r = (r * vol_mag(s_main_r)) >> 15;
    int32_t m = (l > r) ? l : r;
    if (m == 0) {
        *vol = 0;
        *pan = 64;
        return;
    }
    /* 2.5x SPU voice gain so sequenced BGM (bank vol=64..80) matches XA/SFX level on DS hardware */
    int32_t v7 = (m * 5 + 256) >> 9;
    if (v7 > 127) v7 = 127;
    *vol = (uint8_t)v7;
    *pan = (l == r) ? 64 : (uint8_t)(64 + ((r - l) * 63) / m);
}

static void chan_release(Voice *v) {
    if (v->ch >= 0) {
        soundKill(v->ch);
        s_ch_owner[(int)v->ch] = -1;
        v->ch = -1;
    }
}

static ITCM_CODE void fill_ring(Voice *v, int16_t *ring, uint32_t target) {
    if (target <= v->wpos) return;
    uint32_t start = v->wpos;
    /* Drain any leftover samples in v->dec */
    while (v->wpos < target && v->dec_i < 28u) {
        ring[v->wpos & (RING - 1u)] = v->dec[v->dec_i++];
        v->wpos++;
        if (v->ended && v->dec_i >= 28u && v->end_pos == 0) v->end_pos = v->wpos;
    }
    /* Fast direct-to-ring 28-sample block decode (zero intermediate copy!) */
    while (!v->ended && v->wpos + 28u <= target) {
        uint32_t idx = v->wpos & (RING - 1u);
        if (idx + 28u <= RING) {
            decode_block_to(v, ring + idx);
            v->wpos += 28u;
            if (v->ended && v->end_pos == 0) v->end_pos = v->wpos;
        } else {
            decode_block(v);
            while (v->dec_i < 28u) {
                ring[v->wpos & (RING - 1u)] = v->dec[v->dec_i++];
                v->wpos++;
            }
            if (v->ended && v->end_pos == 0) v->end_pos = v->wpos;
        }
    }
    /* Tail (< 28 samples or ended silence) */
    while (v->wpos < target) {
        int16_t s = 0;
        if (!v->ended || v->dec_i < 28u) {
            if (v->dec_i >= 28u) decode_block(v);
            s = v->dec[v->dec_i++];
            if (v->ended && v->dec_i >= 28u && v->end_pos == 0) v->end_pos = v->wpos + 1u;
        }
        ring[v->wpos & (RING - 1u)] = s;
        v->wpos++;
    }
    if (target > start) {
        uint32_t a = start & (RING - 1u), b = target & (RING - 1u);
        if (target - start >= RING || b <= a) {
            DC_FlushRange(ring, RING * 2u);
        } else {
            DC_FlushRange(ring + a, (b - a) * 2u);
        }
    }
}

static inline uint32_t lead_of(uint32_t rate) {
    uint32_t l = ((rate * 3u) >> 7) + 96u; /* ~23 ms lead at 80 Hz tick */
    return (l > RING - 64u) ? (RING - 64u) : l;
}

static inline void advance_voice(Voice *v, uint32_t dt) {
    if (v->period == 0u || v->inv_period == 0u) voice_set_rate(v, v->rate ? v->rate : 100u);
    uint32_t per = v->period;
    uint64_t t = (uint64_t)dt + (uint64_t)v->rrem;
    uint32_t q = (uint32_t)((t * (uint64_t)v->inv_period) >> 32);
    uint64_t rem = t - (uint64_t)q * (uint64_t)per;
    while (rem >= per) { rem -= per; q++; }
    v->rpos += q;
    v->rrem = (uint32_t)rem;
}

/* ---- 200 Hz Timer 1 IRQ ---- */
volatile uint32_t g_nds_spu_irq_clk = 0;
static ITCM_CODE void spu_tick_irq(void) {
    uint32_t now = cpuGetTiming();
    uint32_t dt = now - s_last_clk;
    /* 44100 / 33513982 = 5652266 / 2^32 */
    uint32_t n44 = (uint32_t)(((uint64_t)dt * 5652266ULL) >> 32);
    s_last_clk = now;

    for (int i = 0; i < SPU_VOICES; i++) {
        Voice *v = &s_v[i];
        if (!v->keyed) continue;
        env_run(v, n44);
        if (v->ch < 0) {
            if (v->phase == PHASE_OFF) v->keyed = 0;
            continue;
        }
        advance_voice(v, dt);
        if (v->phase == PHASE_OFF || (v->phase == PHASE_RELEASE && v->env < 64) || (v->ended && v->end_pos && v->rpos >= v->end_pos)) {
            if (v->ended) v->env = 0;
            v->phase = PHASE_OFF;
            v->keyed = 0;
            chan_release(v);
            continue;
        }
        {
            uint8_t vol, pan;
            hw_levels(v, &vol, &pan);
            int dv = (int)vol - (int)v->hw_vol;
            if (vol != v->hw_vol && (vol == 0 || dv >= 2 || dv <= -2)) { soundSetVolume(v->ch, vol); v->hw_vol = vol; }
            int dp = (int)pan - (int)v->hw_pan;
            if (dp >= 2 || dp <= -2) { soundSetPan(v->ch, pan); v->hw_pan = pan; }
            if (v->wpos < v->rpos) v->wpos = v->rpos;
            if (vol > 0 || v->hw_vol > 0 || v->phase == PHASE_ATTACK) {
                fill_ring(v, s_ring[(int)v->ch], v->rpos + lead_of(v->rate));
            }
        }
    }

    /* Advance XA playback cursor & handle underrun/idle stop */
    if (s_xa_on) {
        uint32_t per = hw_period(s_xa_rate);
        uint64_t t = (uint64_t)dt + s_xa_rrem;
        uint32_t q = (t < 0x80000000u) ? ((uint32_t)t / per) : (uint32_t)(t / per);
        s_xa_r += q;
        s_xa_rrem = (uint32_t)(t - (uint64_t)q * per);

        if ((int32_t)(s_xa_w - s_xa_r) <= 0) {
            /* Underrun: zero ahead so we don't loop stale audio */
            uint32_t len = XA_LEN;
            uint32_t mask = len - 1u;
            uint32_t fill_n = XA_REFILL;
            if (fill_n > len) fill_n = len;
            uint32_t w = s_xa_r;
            if (s_xa_mono) {
                for (uint32_t k = 0; k < fill_n; k++) XA_M[(w + k) & mask] = 0;
            } else {
                for (uint32_t k = 0; k < fill_n; k++) {
                    s_xa[0][(w + k) & mask] = 0;
                    s_xa[1][(w + k) & mask] = 0;
                }
            }
            DC_FlushRange(s_xa, sizeof(s_xa));
            s_xa_w = s_xa_r + fill_n;
            s_xa_idle++;
            if (s_xa_idle > TICK_HZ) { /* >1 s idle -> stop channels */
                soundKill(VOICE_CHANNELS);
                soundKill(VOICE_CHANNELS + 1);
                s_xa_on = 0;
                s_xa_w = s_xa_r = s_xa_rrem = 0;
                s_xa_idle = 0;
            }
        } else {
            s_xa_idle = 0;
        }
    }
    g_nds_spu_irq_clk += (cpuGetTiming() - now);
}

/* ---- Channel allocator ---- */
static int alloc_channel(int voice_idx) {
    /* Free channel first */
    for (int c = 0; c < VOICE_CHANNELS; c++) {
        if (s_ch_owner[c] < 0) return c;
    }
    /* Otherwise steal lowest-volume voice (preferring releasing voices) */
    int best = 0;
    int best_score = 0x7FFFFFFF;
    for (int c = 0; c < VOICE_CHANNELS; c++) {
        int vi = s_ch_owner[c];
        if (vi < 0 || !s_v[vi].keyed) return c;
        int score = (int)s_v[vi].hw_vol + (s_v[vi].phase == PHASE_RELEASE ? 0 : 256);
        /* Give SFX voices (16..23) priority over BGM voices (0..15) */
        if (vi >= 16) score += 128;
        if (score < best_score) {
            best_score = score;
            best = c;
        }
    }
    int victim = s_ch_owner[best];
    if (victim >= 0 && victim != voice_idx) {
        soundKill(best);
        s_v[victim].ch = -1;
        s_ch_owner[best] = -1;
    }
    return best;
}

static void key_on_voice_locked(int i, int *out_ch) {
    Voice *v = &s_v[i];
    if (v->ch >= 0) chan_release(v);
    v->cur = v->start_addr & (SPU_RAM_SIZE - 1u);
    v->repeat = v->loop_addr ? (v->loop_addr & (SPU_RAM_SIZE - 1u)) : v->cur;
    v->old = 0;
    v->older = 0;
    v->dec_i = 28;
    v->ended = 0;
    v->end_pos = 0;
    v->phase = PHASE_ATTACK;
    v->env = 0;
    v->env_ctr = 0;
    voice_set_rate(v, pitch_rate(v->pitch));
    v->wpos = 0;
    v->rpos = 0;
    v->rrem = 0;
    v->pin_lo = (uint16_t)(v->cur >> PAGE_SHIFT);
    v->pin_hi = (uint16_t)((v->pin_lo + 4u < PAGE_COUNT) ? (v->pin_lo + 4u) : (PAGE_COUNT - 1u));
    v->keyed = 1;

    /* If starting page isn't loaded at all, don't waste a DS channel */
    if (!s_page[v->pin_lo]) {
        v->ended = 1;
        v->phase = PHASE_OFF;
        v->keyed = 0;
        *out_ch = -1;
        g_nds_spu_drops++;
        return;
    }

    int c = alloc_channel(i);
    s_ch_owner[c] = (int8_t)i;
    v->ch = -1; /* set after async FIFO send */
    fill_ring(v, s_ring[c], lead_of(v->rate));
    /* Step 1 tick (5 ms) before computing initial hw_vol so instant-attack percussion/SFX don't start muted */
    env_run(v, 44100u / TICK_HZ);
    hw_levels(v, &v->hw_vol, &v->hw_pan);
    *out_ch = c;
    g_nds_spu_kon++;
    if (i < 16) {
        g_nds_bgm_kon++;
        if (v->hw_vol > g_nds_bgm_maxv) g_nds_bgm_maxv = v->hw_vol;
        g_nds_bgm_addr = v->start_addr;
        g_nds_bgm_rate = v->rate;
    } else {
        g_nds_sfx_kon++;
    }
}

/* ---- Public init & main-thread sequence tick ---- */
void nds_spu_init(void) {
    if (s_inited) return;
    s_inited = 1;
    memset(s_v, 0, sizeof(s_v));
    for (int i = 0; i < SPU_VOICES; i++) {
        s_v[i].ch = -1;
        s_v[i].adsr1 = 0x00FF;
        s_v[i].adsr2 = 0x0000;
    }
    for (int c = 0; c < VOICE_CHANNELS; c++) s_ch_owner[c] = -1;
    soundEnable();
    s_last_clk = cpuGetTiming();
    s_seq_last_clk = s_last_clk;
    s_seq_rem = 0;
    timerStart(1, ClockDivider_1024, TIMER_FREQ_1024((int)TICK_HZ), spu_tick_irq);
}

void nds_spu_tick(void) {
    /* Drain any stray ARM7 FIFO_SOUND replies */
    { int ime = enterCriticalSection(); while (fifoCheckValue32(FIFO_SOUND)) (void)fifoGetValue32(FIFO_SOUND); leaveCriticalSection(ime); }

    if (!s_seq_timer_enabled) return;
    /* Drive MML2's native sequenced BGM at 416.67 Hz (PS1 ROOT_COUNTER_2 = 2.4 ms/tick) */
    uint32_t now = cpuGetTiming();
    uint32_t dt = now - s_seq_last_clk;
    s_seq_last_clk = now;
    /* 1 tick = BUS_CLOCK / 416.6667 = 33513982 * 3 / 1250 = 80434 bus ticks */
    const uint32_t k_seq_period = 80434u;
    uint32_t acc = s_seq_rem + dt;
    int steps = 0;
    while (acc >= k_seq_period && steps < 16) {
        acc -= k_seq_period;
        UpdateSequencePlayback();
        steps++;
    }
    if (acc >= k_seq_period * 16u) acc = 0;
    s_seq_rem = acc;
}

/* ---- Elysium StoreSoundSamples (exact parameter order: address, samples, bytes!) ---- */
void StoreSoundSamples(uint32_t address, const void *samples, uint32_t bytes) {
    if (!s_inited) nds_spu_init();
    spu_ram_write(address, samples, bytes);
}

/* ---- XA Audio Playback API ---- */
static void xa_flush_range(uint32_t w0, uint32_t count) {
    if (count == 0) return;
    if (s_xa_mono) {
        uint32_t len = 2u * XA_RING;
        if (count >= len) { DC_FlushRange(s_xa, sizeof(s_xa)); return; }
        uint32_t pos = w0 & (len - 1u);
        uint32_t first = len - pos;
        if (first >= count) {
            DC_FlushRange(XA_M + pos, count * 2u);
        } else {
            DC_FlushRange(XA_M + pos, first * 2u);
            DC_FlushRange(XA_M, (count - first) * 2u);
        }
    } else {
        uint32_t len = XA_RING;
        if (count >= len) { DC_FlushRange(s_xa, sizeof(s_xa)); return; }
        uint32_t pos = w0 & (len - 1u);
        uint32_t first = len - pos;
        if (first >= count) {
            DC_FlushRange(s_xa[0] + pos, count * 2u);
            DC_FlushRange(s_xa[1] + pos, count * 2u);
        } else {
            DC_FlushRange(s_xa[0] + pos, first * 2u);
            DC_FlushRange(s_xa[0], (count - first) * 2u);
            DC_FlushRange(s_xa[1] + pos, first * 2u);
            DC_FlushRange(s_xa[1], (count - first) * 2u);
        }
    }
}

void nds_spu_xa_set_volume(int vol_percent) {
    if (vol_percent < 0) vol_percent = 0;
    if (vol_percent > 127) vol_percent = 127;
    s_xa_vol = (uint8_t)vol_percent;
    if (s_xa_on) {
        soundSetVolume(VOICE_CHANNELS, s_xa_vol);
        soundSetVolume(VOICE_CHANNELS + 1, s_xa_vol);
    }
}

void nds_spu_xa_stop(void) {
    int ime = enterCriticalSection();
    if (s_xa_on) {
        soundKill(VOICE_CHANNELS);
        soundKill(VOICE_CHANNELS + 1);
    }
    s_xa_on = 0;
    s_xa_w = s_xa_r = s_xa_rrem = 0;
    s_xa_idle = 0;
    s_xa_half_odd = 0;
    leaveCriticalSection(ime);
}

uint32_t nds_spu_xa_buffered(void) {
    if (!s_xa_on) return s_xa_w;
    if (s_xa_idle > 0) return 0u;
    int32_t diff = (int32_t)(s_xa_w - s_xa_r);
    return (diff > 0) ? (uint32_t)diff : 0u;
}

void nds_spu_xa_push(const int16_t *pcm, int channels, uint32_t frames, uint32_t rate) {
    if (!pcm || frames == 0 || rate == 0) return;
    if (!s_inited) nds_spu_init();

    int halve = (rate >= 30000u);
    uint32_t out_rate = halve ? (rate >> 1) : rate;
    if (!halve) s_xa_half_odd = 0;

    int ime = enterCriticalSection();
    if (!s_xa_on && s_xa_w == 0) {
        s_xa_mono = (channels == 1) ? 1 : 0;
        s_xa_rate = out_rate;
    } else if (s_xa_on && out_rate != s_xa_rate) {
        s_xa_rate = out_rate;
        soundSetFreq(VOICE_CHANNELS, (uint16_t)out_rate);
        soundSetFreq(VOICE_CHANNELS + 1, (uint16_t)out_rate);
    }

    if (s_xa_on && (int32_t)(s_xa_w - s_xa_r) < 0) s_xa_w = s_xa_r;

    uint32_t w0 = s_xa_w;
    uint32_t w = w0;
    if (s_xa_mono) {
        uint32_t mask = 2u * XA_RING - 1u;
        if (!halve) {
            if (channels == 1) {
                for (uint32_t f = 0; f < frames; f++) XA_M[w++ & mask] = pcm[f];
            } else {
                for (uint32_t f = 0; f < frames; f++) {
                    XA_M[w++ & mask] = (int16_t)(((int32_t)pcm[f * 2u] + (int32_t)pcm[f * 2u + 1u]) >> 1);
                }
            }
        } else {
            int32_t hl = s_xa_half_l;
            uint8_t odd = s_xa_half_odd;
            for (uint32_t f = 0; f < frames; f++) {
                int32_t x = (channels == 1) ? pcm[f] : (((int32_t)pcm[f * 2u] + (int32_t)pcm[f * 2u + 1u]) >> 1);
                if (!odd) { hl = x; odd = 1; continue; }
                XA_M[w++ & mask] = (int16_t)((hl + x) >> 1);
                odd = 0;
            }
            s_xa_half_l = hl; s_xa_half_odd = odd;
        }
    } else {
        uint32_t mask = XA_RING - 1u;
        if (!halve) {
            for (uint32_t f = 0; f < frames; f++) {
                uint32_t k = w++ & mask;
                s_xa[0][k] = pcm[f * 2u];
                s_xa[1][k] = pcm[f * 2u + 1u];
            }
        } else {
            int32_t hl = s_xa_half_l, hr = s_xa_half_r;
            uint8_t odd = s_xa_half_odd;
            for (uint32_t f = 0; f < frames; f++) {
                int32_t l = pcm[f * 2u], r = pcm[f * 2u + 1u];
                if (!odd) { hl = l; hr = r; odd = 1; continue; }
                uint32_t k = w++ & mask;
                s_xa[0][k] = (int16_t)((hl + l) >> 1);
                s_xa[1][k] = (int16_t)((hr + r) >> 1);
                odd = 0;
            }
            s_xa_half_l = hl; s_xa_half_r = hr; s_xa_half_odd = odd;
        }
    }
    s_xa_w = w;
    s_xa_idle = 0;
    xa_flush_range(w0, w - w0);

    int start_now = (!s_xa_on && s_xa_w >= XA_LEAD);
    if (start_now) {
        s_xa_r = 0;
        s_xa_rrem = 0;
        s_xa_on = 1;
    }
    leaveCriticalSection(ime);

    if (start_now) {
        uint32_t len = XA_LEN;
        play_async_vp(VOICE_CHANNELS,     s_xa_mono ? XA_M : s_xa[0], len * 2u, (uint16_t)out_rate, s_xa_vol, 0);
        play_async_vp(VOICE_CHANNELS + 1, s_xa_mono ? XA_M : s_xa[1], len * 2u, (uint16_t)out_rate, s_xa_vol, 127);
    }
}

/* ---- PS1 libspu API ---- */
void SpuInit(void) { nds_spu_init(); }
void SpuQuit(void) {
    nds_spu_xa_stop();
    SpuSetKey(0, 0x00FFFFFFu);
}

long SpuSetTransferMode(long mode) { return mode; }
unsigned long SpuSetTransferStartAddr(unsigned long address) {
    s_transfer_addr = (uint32_t)(address & (SPU_RAM_SIZE - 1u));
    return s_transfer_addr;
}
unsigned long SpuWrite(unsigned char *address, unsigned long bytes) {
    if (address && bytes) {
        spu_ram_write(s_transfer_addr, address, (uint32_t)bytes);
        s_transfer_addr = (s_transfer_addr + (uint32_t)bytes) & (SPU_RAM_SIZE - 1u);
    }
    return bytes;
}
unsigned long SpuWritePartly(unsigned char *address, unsigned long bytes) {
    return SpuWrite(address, bytes);
}
long SpuIsTransferCompleted(long flag) { (void)flag; return 1; }

void SpuSetCommonAttr(SpuCommonAttr *attr) {
    if (!attr) return;
    if (attr->mask & AUDIO_COMMON_MASTER_VOLUME) {
        s_main_l = attr->mvol.left;
        s_main_r = attr->mvol.right;
    }
}

static void apply_voice_attr_locked(int i, const SpuVoiceAttr *attr) {
    if (i < 0 || i >= SPU_VOICES || !attr) return;
    Voice *v = &s_v[i];
    uint32_t m = (uint32_t)attr->mask;
    if (m == 0) m = 0xFFFFFFFFu;
    if (m & 0x001u) v->vol_l = attr->volume.left;
    if (m & 0x002u) v->vol_r = attr->volume.right;
    if (m & AUDIO_VOICE_PITCH) {
        v->pitch = attr->pitch;
        voice_set_rate(v, pitch_rate(v->pitch));
        if (v->ch >= 0) soundSetFreq(v->ch, (uint16_t)v->rate);
    }
    if (m & AUDIO_VOICE_ADDRESS) v->start_addr = (uint32_t)attr->addr;
    if (m & 0x10000u)            v->loop_addr  = (uint32_t)attr->loop_addr;
    if (m & AUDIO_VOICE_ADSR1)   v->adsr1 = attr->adsr1;
    if (m & AUDIO_VOICE_ADSR2)   v->adsr2 = attr->adsr2;
}

void SpuSetVoiceAttr(SpuVoiceAttr *attr) {
    if (!attr) return;
    int ime = enterCriticalSection();
    uint32_t bits = (uint32_t)attr->voice;
    for (int i = 0; i < SPU_VOICES; i++) {
        if (bits & (1u << i)) apply_voice_attr_locked(i, attr);
    }
    leaveCriticalSection(ime);
}

void SpuNSetVoiceAttr(int vnum, SpuVoiceAttr *attr) {
    if (!attr || vnum < 0 || vnum >= SPU_VOICES) return;
    int ime = enterCriticalSection();
    apply_voice_attr_locked(vnum, attr);
    leaveCriticalSection(ime);
}

void SpuLSetVoiceAttr(int count, SpuLVoiceAttr *updates) {
    if (!updates || count <= 0) return;
    int ime = enterCriticalSection();
    for (int k = 0; k < count; k++) {
        apply_voice_attr_locked(updates[k].voiceNum, &updates[k].attr);
    }
    leaveCriticalSection(ime);
}

void SpuSetVoiceVolume(int vnum, short l, short r) {
    if (vnum < 0 || vnum >= SPU_VOICES) return;
    int ime = enterCriticalSection();
    s_v[vnum].vol_l = l;
    s_v[vnum].vol_r = r;
    leaveCriticalSection(ime);
}

void SpuSetVoicePitch(int vnum, unsigned short pitch) {
    if (vnum < 0 || vnum >= SPU_VOICES) return;
    int ime = enterCriticalSection();
    s_v[vnum].pitch = pitch;
    voice_set_rate(&s_v[vnum], pitch_rate(pitch));
    if (s_v[vnum].ch >= 0) soundSetFreq(s_v[vnum].ch, (uint16_t)s_v[vnum].rate);
    leaveCriticalSection(ime);
}

void SpuSetVoiceStartAddr(int vnum, unsigned long addr) {
    if (vnum < 0 || vnum >= SPU_VOICES) return;
    int ime = enterCriticalSection();
    s_v[vnum].start_addr = (uint32_t)addr;
    leaveCriticalSection(ime);
}

void SpuSetVoiceADSRAttr(int vnum, unsigned short ar, unsigned short dr, unsigned short sr,
                         unsigned short rr, unsigned short sl, long am, long sm, long rm) {
    if (vnum < 0 || vnum >= SPU_VOICES) return;
    uint16_t a1 = (uint16_t)(((am ? 1u : 0u) << 15) | ((ar & 0x7Fu) << 8) | ((dr & 0x0Fu) << 4) | (sl & 0x0Fu));
    uint16_t a2 = (uint16_t)(((sm & 1u) << 15) | (((sm >> 1) & 1u) << 14) | ((sr & 0x7Fu) << 6) | ((rm ? 1u : 0u) << 5) | (rr & 0x1Fu));
    int ime = enterCriticalSection();
    s_v[vnum].adsr1 = a1;
    s_v[vnum].adsr2 = a2;
    leaveCriticalSection(ime);
}

void SpuSetKey(long on_off, unsigned long voice_bit) {
    if (!s_inited) nds_spu_init();
    uint32_t mask = (uint32_t)voice_bit & 0x00FFFFFFu;
    if (!mask) return;

    if (on_off) {
        for (int i = 0; i < SPU_VOICES; i++) {
            if (!(mask & (1u << i))) continue;
            int c = -1;
            int ime = enterCriticalSection();
            key_on_voice_locked(i, &c);
            uint32_t rate = s_v[i].rate;
            uint8_t vol = s_v[i].hw_vol;
            uint8_t pan = s_v[i].hw_pan;
            leaveCriticalSection(ime);
            if (c >= 0) {
                play_async_vp(c, s_ring[c], RING * 2u, (uint16_t)rate, vol, pan);
                ime = enterCriticalSection();
                if (s_ch_owner[c] == i) {
                    s_v[i].ch = (int8_t)c;
                    s_v[i].rpos = 0;
                    s_v[i].rrem = 0;
                }
                leaveCriticalSection(ime);
            }
        }
    } else {
        int ime = enterCriticalSection();
        for (int i = 0; i < SPU_VOICES; i++) {
            if ((mask & (1u << i)) && s_v[i].keyed && s_v[i].phase != PHASE_OFF) {
                s_v[i].phase = PHASE_RELEASE;
                s_v[i].env_ctr = 0;
            }
        }
        leaveCriticalSection(ime);
    }
}

long SpuRGetAllKeysStatus(long min, long max, char *status) {
    if (!status) return 0;
    if (min < 0) min = 0;
    if (max >= SPU_VOICES) max = SPU_VOICES - 1;
    int ime = enterCriticalSection();
    for (long i = min; i <= max; i++) {
        const Voice *v = &s_v[i];
        char st = 0;
        if (v->keyed && v->phase != PHASE_OFF) {
            if (v->phase == PHASE_RELEASE) st = 2;
            else if (v->ended && v->env == 0) st = 3;
            else st = 1;
        }
        status[i - min] = st;
    }
    leaveCriticalSection(ime);
    return 0;
}

void SpuGetVoiceEnvelope(int voice, short *envelope) {
    if (!envelope) return;
    if (voice < 0 || voice >= SPU_VOICES) { *envelope = 0; return; }
    *envelope = (short)s_v[voice].env;
}

long SpuSetReverb(long on_off) { return on_off; }
long SpuReserveReverbWorkArea(long on_off) { return on_off; }
long SpuClearReverbWorkArea(long mode) { (void)mode; return 0; }
long SpuSetReverbModeParam(SpuReverbAttr *attr) { (void)attr; return 0; }
void SpuSetReverbModeDepth(short l, short r) { (void)l; (void)r; }
unsigned long SpuSetReverbVoice(long on_off, unsigned long voice_bit) { (void)on_off; return voice_bit; }

SpuStEnv *SpuStInit(long mode) { (void)mode; static SpuStEnv s_st; return &s_st; }
long SpuStQuit(void) { return 0; }
long SpuStTransfer(long flag, unsigned long voice_bit) { (void)flag; (void)voice_bit; return 0; }
SpuStCallbackProc SpuStSetPreparationFinishedCallback(SpuStCallbackProc func) { return func; }
SpuStCallbackProc SpuStSetTransferFinishedCallback(SpuStCallbackProc func) { return func; }
SpuStCallbackProc SpuStSetStreamFinishedCallback(SpuStCallbackProc func) { return func; }

void InitializeAudioTimer(void) {
    if (!s_inited) nds_spu_init();
    s_seq_last_clk = cpuGetTiming();
    s_seq_rem = 0;
    s_seq_timer_enabled = 1;
}
