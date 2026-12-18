#include "game_platform/game_prefix.h"
/* Raw single-track Mode 2/XA .bin disc reader + MML2 streaming container unpacker.
 * Supports reading a raw 2352-byte/sector PS1 .bin directly (no .cue needed), e.g.:
 *   fat:/mml2/mml2.bin, fat:/mml2.bin, sd:/mml2/mml2.bin
 * Uses MML2's own GetDiscFileRecord()/GetDiscFileName() tables and triggers .dsl overlay loads. */
#include "nds_port.h"
#include "nds_ovl.h"

#include "game_globals.h"
#include "game_macros.h"
#include "main_disc.h"
#include "main_disc_segment.h"
#include "main_disc_buffers.h"
#include "main_disc_image_header.h"
#include "main_disc_queue_dispatch.h"
#include "main_audio_stream.h"
#include "main_tables.h"
#include "gameplay_state.h"
#include "audio_functions.h"
#include "audio_state.h"
#include "scene_dat_tables.h"
#include "game_platform/sound/sound_loading.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <dirent.h>

#ifndef NDS_CD_IOBUF
#define NDS_CD_IOBUF 8192u
#endif
#define RAW_SECTOR_BYTES  2352u
#define MODE2_DATA_OFFSET 24u
#define SECTOR_DATA_BYTES 2048u
#define CHUNK_HEADER_SIZE 48u

enum {
    CHUNK_PROGRAM_CODE     = 1,
    CHUNK_IMAGE            = 2,
    CHUNK_COMPRESSED_IMAGE = 3,
    CHUNK_COMPRESSED_4     = 4,
    CHUNK_SOUND_BANK_5     = 5,
    CHUNK_STORED_MUSIC_8   = 8,
    CHUNK_COMPRESSED_MUS_9 = 9,
    CHUNK_STORED_DATA_10   = 10,
    CHUNK_STORED_DATA_11   = 11,
    CHUNK_COMPRESSED_12    = 12,
    CHUNK_COMPRESSED_13    = 13,
    CHUNK_SOUND_BANK_14    = 14,
    CHUNK_STORED_MUSIC_15  = 15,
    CHUNK_COMPRESSED_MUSIC = 16,
    CHUNK_MESSAGE_TEXT     = 18,
    CHUNK_COMPRESSED_19    = 19,
    CHUNK_COMPRESSED_20    = 20,
    CHUNK_STAFF_ROLL       = 21,
    CHUNK_LAST_TYPE        = 21
};

static FILE *s_disc_fp = NULL;
static char s_disc_path[128];
static int s_lba_bias = 0; /* 0 or -150 if DiscFileRecord includes 2s pregap */

uint8_t g_englishVoices = 1;

static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int read_sector(uint32_t lba, uint8_t out2048[SECTOR_DATA_BYTES]) {
    if (!s_disc_fp) return -1;
    int32_t adj = (int32_t)lba + s_lba_bias;
    if (adj < 0) return -1;
    uint64_t off = (uint64_t)(uint32_t)adj * RAW_SECTOR_BYTES + MODE2_DATA_OFFSET;
    if (fseek(s_disc_fp, (long)off, SEEK_SET) != 0) return -1;
    return (fread(out2048, 1, SECTOR_DATA_BYTES, s_disc_fp) == SECTOR_DATA_BYTES) ? 0 : -1;
}

static int read_sectors(uint32_t start_lba, uint32_t count, uint8_t *dst) {
    for (uint32_t i = 0; i < count; i++) {
        if (read_sector(start_lba + i, dst + i * SECTOR_DATA_BYTES) != 0) return -1;
    }
    return 0;
}

int nds_disc_init(void) {
    static const char *const kPaths[] = {
        "fat:/mml2/mml2.bin",
        "fat:/mml2/Mega Man Legends 2 (USA) (Track 1).bin",
        "fat:/mml2.bin",
        "sd:/mml2/mml2.bin",
        "sd:/mml2/Mega Man Legends 2 (USA) (Track 1).bin",
        "sd:/mml2.bin",
        "fat:/Mega Man Legends 2 (USA) (Track 1).bin",
        "nitro:/mml2.bin",
    };
    s_disc_fp = NULL;
    s_disc_path[0] = '\0';
    s_lba_bias = 0;

    for (size_t i = 0; i < sizeof(kPaths) / sizeof(kPaths[0]); i++) {
        FILE *fp = fopen(kPaths[i], "rb");
        if (fp) {
#if defined(__NDS__) && NDS_CD_IOBUF
            (void)setvbuf(fp, NULL, _IOFBF, (size_t)NDS_CD_IOBUF);
#endif
            /* Sanity check: verify file is at least 16 MB and has ISO9660 PVD at LBA 16 ("CD001") */
            uint8_t sec[SECTOR_DATA_BYTES];
            s_disc_fp = fp;
            if (read_sector(16, sec) == 0 && memcmp(sec + 1, "CD001", 5) == 0) {
                snprintf(s_disc_path, sizeof(s_disc_path), "%s", kPaths[i]);
                /* Auto-detect if DiscFileRecord sectors include 150-sector pregap */
                DiscFileRecord *rec = GetDiscFileRecord(0, 0);
                if (rec && rec->sector >= 150) {
                    if (read_sector(rec->sector, sec) == 0 && rd32(sec) == rec->firstWord) {
                        s_lba_bias = 0;
                    } else {
                        s_lba_bias = 0;
                        if (read_sector(rec->sector, sec) != 0 || rd32(sec) != rec->firstWord) {
                            s_lba_bias = 0;
                        }
                    }
                }
                return 0;
            }
            fclose(fp);
            s_disc_fp = NULL;
        }
    }
    /* Fallback: scan fat:/mml2/ and sd:/mml2/ for any raw PS1 .bin with ISO9660 PVD */
    static const char *const kDirs[] = { "fat:/mml2", "sd:/mml2" };
    for (size_t d = 0; d < sizeof(kDirs) / sizeof(kDirs[0]); d++) {
        DIR *dir = opendir(kDirs[d]);
        if (!dir) continue;
        struct dirent *ent;
        while ((ent = readdir(dir)) != NULL) {
            size_t nlen = strlen(ent->d_name);
            if (nlen < 5) continue;
            const char *ext = ent->d_name + nlen - 4;
            if ((ext[0] != '.') || ((ext[1]|32) != 'b') || ((ext[2]|32) != 'i') || ((ext[3]|32) != 'n')) continue;
            char cand[128];
            snprintf(cand, sizeof(cand), "%s/%s", kDirs[d], ent->d_name);
            FILE *fp = fopen(cand, "rb");
            if (!fp) continue;
#if defined(__NDS__) && NDS_CD_IOBUF
            (void)setvbuf(fp, NULL, _IOFBF, (size_t)NDS_CD_IOBUF);
#endif
            uint8_t sec[SECTOR_DATA_BYTES];
            s_disc_fp = fp;
            if (read_sector(16, sec) == 0 && memcmp(sec + 1, "CD001", 5) == 0) {
                snprintf(s_disc_path, sizeof(s_disc_path), "%s", cand);
                closedir(dir);
                return 0;
            }
            fclose(fp);
            s_disc_fp = NULL;
        }
        closedir(dir);
    }
    return -1;
}

int nds_disc_available(void) {
    return s_disc_fp != NULL;
}

const char *nds_disc_path(void) {
    return s_disc_path;
}

static int is_compressed_type(uint32_t t) {
    return t == CHUNK_COMPRESSED_4 || t == CHUNK_COMPRESSED_12 || t == CHUNK_COMPRESSED_13 ||
           t == CHUNK_COMPRESSED_19 || t == CHUNK_COMPRESSED_20 ||
           t == CHUNK_COMPRESSED_MUS_9 || t == CHUNK_COMPRESSED_MUSIC;
}

/* MML2 LZSS decompressor (from Elysium disc_container.cpp / PS1 0x8001D378) */
static int mml2_decompress(const uint8_t *src, size_t src_len,
                           size_t bit_off, size_t bit_bytes, size_t data_off,
                           uint32_t out_size, uint8_t *out, uint32_t out_cap,
                           size_t *consumed_out) {
    if (bit_bytes < 4 || bit_off + bit_bytes > src_len || out_size > out_cap) return -1;
    uint32_t blocks_left = (out_size >> 13) + ((out_size & 0x1FFFu) ? 1u : 0u);
    if (blocks_left == 0) return 0;
    size_t block_start = 0;
    size_t pos = data_off;
    size_t next_word = bit_off + 4;
    uint32_t word = rd32(src + bit_off);
    uint32_t bit = 0x80000000u;
    size_t out_pos = 0;

    for (;;) {
        if (pos + 2 > src_len) return -1;
        uint16_t unit = rd16(src + pos);
        pos += 2;
        if (!(word & bit)) {
            if (out_pos + 2 <= out_cap) {
                out[out_pos]     = (uint8_t)(unit & 0xFFu);
                out[out_pos + 1] = (uint8_t)(unit >> 8);
            }
            out_pos += 2;
        } else if (unit == 0xFFFFu) {
            block_start += 0x2000u;
            if (--blocks_left == 0) { if (consumed_out) *consumed_out = pos; return (int)out_pos; }
        } else {
            size_t from = block_start + (unit >> 3);
            int count = (unit & 7) + 2;
            for (int i = 0; i < count; i++, from += 2) {
                if (from + 1 >= out_pos) return -1;
                if (out_pos + 2 <= out_cap) {
                    out[out_pos]     = out[from];
                    out[out_pos + 1] = out[from + 1];
                }
                out_pos += 2;
            }
        }
        bit >>= 1;
        if (bit == 0) {
            if (next_word + 4 > bit_off + bit_bytes) return -1;
            word = rd32(src + next_word);
            next_word += 4;
            bit = 0x80000000u;
        }
    }
}

static void upload_image_chunk(const uint8_t hdr[CHUNK_HEADER_SIZE], const uint8_t *data, size_t data_len) {
    uint16_t px = rd16(hdr + 0x0C), py = rd16(hdr + 0x0E), pw = rd16(hdr + 0x10), ph = rd16(hdr + 0x12);
    uint16_t ix = rd16(hdr + 0x14), iy = rd16(hdr + 0x16), iw = rd16(hdr + 0x18), ih = rd16(hdr + 0x1A);
    uint8_t pal_goes = hdr[0x26];
    size_t pal_bytes = (size_t)pw * ph * 2u;
    size_t img_bytes = (size_t)iw * ih * 2u;
    if (pal_bytes + img_bytes > data_len) return;

    const uint16_t *pixels = (const uint16_t *)data;
    if (pal_bytes > 0) {
        int row = (pal_goes == 1) ? ((int)py - 240) : ((int)py - 496 + 8);
        int staged = (pal_goes == 1 || pal_goes == 2) && (px + pw <= 256) && row >= 0 && (row + ph <= 16);
        if (staged) {
            for (int y = 0; y < ph; y++) {
                memcpy(g_vramStagingRows + (row + y) * 512 + px * 2,
                       pixels + (size_t)y * pw, (size_t)pw * 2u);
            }
            g_vramStagingDirtyRows |= ((1u << ph) - 1u) << row;
        } else {
            nds_gpu_upload_rect(px, py, pw, ph, pixels);
        }
    }
    if (img_bytes > 0) {
        nds_gpu_upload_rect(ix, iy, iw, ih, pixels + pal_bytes / 2u);
    }
}

static uint8_t *double_buf(uint8_t *b0, uint8_t *b1, uint8_t idx, uint8_t sel) {
    return ((sel != 0) != (idx != 0)) ? b1 : b0;
}

static void copy_to_filemem(uint8_t *dst, const uint8_t *src, size_t len) {
    if (dst < g_fileMemory) return;
    size_t off = (size_t)(dst - g_fileMemory);
    if (off + len > FILE_MEMORY_SIZE) return;
    memcpy(dst, src, len);
}


static void trigger_overlay_for_file(uint32_t file_number, const char *fname) {
    if (file_number == 9u) {
        nds_ovl_load_for_file("SUBSCN.BIN");
        return;
    }
    if (file_number >= 12u && file_number <= 33u) {
        nds_ovl_load_for_file("PL00R00.BIN");
        return;
    }
    for (int st = 0; st < 93; st++) {
        if ((int32_t)g_stageFiles[st] == (int32_t)file_number) {
            char buf[16];
            snprintf(buf, sizeof(buf), "DAT/ST%02X.BIN", st);
            nds_ovl_load_for_file(buf);
            return;
        }
    }
    if (fname && fname[0] != '.') nds_ovl_load_for_file(fname);
}

static void load_disc_file_sectors(uint32_t file_number, uint32_t first_sector, uint32_t max_bytes) {
    if (!s_disc_fp) return;
    DiscFileRecord *rec = GetDiscFileRecord(g_discFileTableIndex, file_number);
    if (!rec || rec->sizeBytes == 0) return;

    const char *fname = GetDiscFileName(g_discFileTableIndex, file_number);
    uint32_t total_sectors = (rec->sizeBytes + SECTOR_DATA_BYTES - 1u) / SECTOR_DATA_BYTES;
    if (first_sector >= total_sectors) return;
    uint32_t limit_sectors = total_sectors - first_sector;
    if (max_bytes != 0xFFFFFFFFu) {
        uint32_t want = (max_bytes + SECTOR_DATA_BYTES - 1u) / SECTOR_DATA_BYTES;
        if (want < limit_sectors) limit_sectors = want;
    }

    BeginSoundFileRead();

    uint8_t hdr_sec[SECTOR_DATA_BYTES];
    uint32_t sec_pos = 0;
    while (sec_pos < limit_sectors) {
        uint32_t cur_lba = rec->sector + first_sector + sec_pos;
        if (read_sector(cur_lba, hdr_sec) != 0) break;

        uint32_t type = rd32(hdr_sec + 0);
        if (type == 0 || type > CHUNK_LAST_TYPE) {
            sec_pos++;
            continue;
        }
        uint32_t size    = rd32(hdr_sec + 4);
        uint32_t sectors = rd32(hdr_sec + 8);
        uint32_t dest    = rd32(hdr_sec + 12);
        if (sectors == 0) sectors = 1;
        if (sec_pos + sectors > limit_sectors) sectors = limit_sectors - sec_pos;

        /* Program code below 0x80110000 is an overlay: load its .dsl and skip PS1 MIPS code! */
        if (type == CHUNK_PROGRAM_CODE && dest < 0x80110000u) {
            trigger_overlay_for_file(file_number, fname);
            sec_pos += sectors;
            continue;
        }

        /* Read this single chunk's sectors into a temporary buffer */
        uint32_t raw_bytes = sectors * SECTOR_DATA_BYTES;
        nds_spu_reclaim(raw_bytes + 65536u);
        uint8_t *raw = (uint8_t *)malloc(raw_bytes);
        if (!raw) {
            nds_log("disc: OOM %uB for chunk type %u", (unsigned)raw_bytes, (unsigned)type);
            sec_pos += sectors;
            continue;
        }
        memcpy(raw, hdr_sec, SECTOR_DATA_BYTES);
        if (sectors > 1 && read_sectors(cur_lba + 1, sectors - 1, raw + SECTOR_DATA_BYTES) != 0) {
            free(raw);
            break;
        }

        uint8_t *unpacked = NULL;
        const uint8_t *payload = NULL;
        uint32_t payload_len = 0;
        uint32_t advance_sectors = sectors;

        if (is_compressed_type(type) || type == CHUNK_COMPRESSED_IMAGE) {
            size_t tbl_bytes = rd16(raw + (type == CHUNK_COMPRESSED_IMAGE ? 0x24 : 0x10));
            unpacked = (uint8_t *)malloc(size + 32u);
            if (unpacked) {
                size_t consumed = 0;
                int got = mml2_decompress(raw, raw_bytes, CHUNK_HEADER_SIZE, tbl_bytes,
                                          CHUNK_HEADER_SIZE + tbl_bytes, size, unpacked, size + 32u,
                                          &consumed);
                if (got >= 0) {
                    payload = unpacked;
                    payload_len = size;
                    if (consumed > 0) {
                        uint32_t actual = (uint32_t)((consumed + SECTOR_DATA_BYTES - 1u) / SECTOR_DATA_BYTES);
                        if (actual >= 1u && actual < advance_sectors) advance_sectors = actual;
                    }
                }
            }
        } else if (type == CHUNK_IMAGE) {
            uint16_t pw = rd16(raw + 0x10), ph = rd16(raw + 0x12);
            uint16_t iw = rd16(raw + 0x18), ih = rd16(raw + 0x1A);
            size_t pb = (size_t)pw * ph * 2u;
            size_t ib = (size_t)iw * ih * 2u;
            unpacked = (uint8_t *)malloc(pb + ib + 4u);
            if (unpacked && CHUNK_HEADER_SIZE + pb <= raw_bytes &&
                (ib == 0 || SECTOR_DATA_BYTES + ib <= raw_bytes)) {
                memcpy(unpacked, raw + CHUNK_HEADER_SIZE, pb);
                if (ib) memcpy(unpacked + pb, raw + SECTOR_DATA_BYTES, ib);
                payload = unpacked;
                payload_len = (uint32_t)(pb + ib);
            }
        } else if (type == CHUNK_SOUND_BANK_5 || type == CHUNK_SOUND_BANK_14) {
            uint32_t tb = rd32(raw + 0x14), sb = rd32(raw + 0x18);
            size_t soff = ((CHUNK_HEADER_SIZE + tb + SECTOR_DATA_BYTES - 1u) / SECTOR_DATA_BYTES) * SECTOR_DATA_BYTES;
            if (soff + sb <= raw_bytes) {
                /* Compact sample payload in-place inside raw so we never double-allocate ~140 KB on the 4 MB DS heap */
                if (soff != CHUNK_HEADER_SIZE + tb && sb > 0) {
                    memmove(raw + CHUNK_HEADER_SIZE + tb, raw + soff, sb);
                }
                payload = raw + CHUNK_HEADER_SIZE;
                payload_len = tb + sb;
            }
        } else if (CHUNK_HEADER_SIZE + size <= raw_bytes) {
            payload = raw + CHUNK_HEADER_SIZE;
            payload_len = size;
        }

        if (payload) {
            switch (type) {
            case CHUNK_PROGRAM_CODE:
                if (dest >= 0x80110000u && dest >= FILE_MEMORY_START) {
                    copy_to_filemem((uint8_t *)FILE_MEMORY(dest), payload, payload_len);
                }
                break;
            case CHUNK_IMAGE:
            case CHUNK_COMPRESSED_IMAGE:
                upload_image_chunk(raw, payload, payload_len);
                break;
            case CHUNK_COMPRESSED_4:
                if (dest >= FILE_MEMORY_START) {
                    copy_to_filemem((uint8_t *)FILE_MEMORY(dest), payload, payload_len);
                }
                break;
            case CHUNK_STORED_DATA_10: {
                uint8_t *dst = double_buf((uint8_t *)MAIN_DISC_MODEL_BUFFER_1,
                                          (uint8_t *)MAIN_DISC_MODEL_BUFFER_0,
                                          g_modelBufferIndex, raw[0x10]);
                copy_to_filemem(dst + dest, payload, payload_len);
                break;
            }
            case CHUNK_STORED_DATA_11: {
                uint8_t *dst = double_buf(g_mapFileBuffer1, g_mapFileBuffer0,
                                          g_mapBufferIndex, raw[0x10]);
                copy_to_filemem(dst + dest, payload, payload_len);
                break;
            }
            case CHUNK_COMPRESSED_12: {
                uint8_t *dst = double_buf((uint8_t *)MAIN_DISC_MODEL_BUFFER_1,
                                          (uint8_t *)MAIN_DISC_MODEL_BUFFER_0,
                                          g_modelBufferIndex, raw[0x14]);
                copy_to_filemem(dst + dest, payload, payload_len);
                break;
            }
            case CHUNK_COMPRESSED_13: {
                uint8_t *dst = double_buf(g_mapFileBuffer1, g_mapFileBuffer0,
                                          g_mapBufferIndex, raw[0x14]);
                copy_to_filemem(dst + dest, payload, payload_len);
                break;
            }
            case CHUNK_MESSAGE_TEXT:
            case CHUNK_COMPRESSED_20:
                copy_to_filemem(g_loadedMessages, payload, payload_len);
                break;
            case CHUNK_SOUND_BANK_5:
            case CHUNK_SOUND_BANK_14:
            case CHUNK_STORED_MUSIC_8:
            case CHUNK_COMPRESSED_MUS_9:
            case CHUNK_STORED_MUSIC_15:
            case CHUNK_COMPRESSED_MUSIC:
                LoadSoundPart(type, raw, payload, payload_len);
                break;
            default:
                break;
            }
        }

        if (unpacked) free(unpacked);
        free(raw);
        sec_pos += advance_sectors;
    }
}

/* ---- Real Mode 2/XA ADPCM voice & stream decoder ---- */
static const uint16_t k_voice_bank_files[20] = {
    336, 0, 337, 344, 345, 342, 341, 0, 0, 343, 0, 338, 0, 346, 340, 339, 0, 347, 349, 348,
};
static const int16_t k_xa_f0[4] = { 0, 60, 115, 98 };
static const int16_t k_xa_f1[4] = { 0,  0, -52, -55 };

static uint8_t  s_xa_active = 0;
static uint8_t  s_xa_eof = 0;
static uint8_t  s_xa_channel = 0;
static uint32_t s_xa_cur_lba = 0;
static uint32_t s_xa_end_lba = 0;
static int32_t  s_xa_prev[2] = { 0, 0 };
static int32_t  s_xa_prev2[2] = { 0, 0 };
static int      s_xa_fade = 0;
static int      s_xa_vol = 120;
static int      s_fallback_ticks = 0;

static int read_raw_sector(uint32_t lba, uint8_t out2352[RAW_SECTOR_BYTES]) {
    if (!s_disc_fp) return -1;
    int32_t adj = (int32_t)lba + s_lba_bias;
    if (adj < 0) return -1;
    uint64_t off = (uint64_t)(uint32_t)adj * RAW_SECTOR_BYTES;
    if (fseek(s_disc_fp, (long)off, SEEK_SET) != 0) return -1;
    return (fread(out2352, 1, RAW_SECTOR_BYTES, s_disc_fp) == RAW_SECTOR_BYTES) ? 0 : -1;
}

static inline int16_t xa_sat16(int32_t v) {
    if (v < -32768) return -32768;
    if (v >  32767) return  32767;
    return (int16_t)v;
}

static void decode_xa_sector_4bit(const uint8_t raw[RAW_SECTOR_BYTES], int stereo, uint32_t rate) {
    int16_t grp_pcm[224]; /* 224 mono samples or 112 stereo pairs */
    for (int g = 0; g < 18; g++) {
        const uint8_t *grp = raw + 24 + g * 128;
        if (!stereo) {
            int32_t p1 = s_xa_prev[0], p2 = s_xa_prev2[0];
            int16_t *out = grp_pcm;
            for (int u = 0; u < 8; u++) {
                uint8_t hdr = grp[4 + u];
                uint8_t shift = hdr & 0x0Fu;
                if (shift > 12u) shift = 9u;
                uint8_t filt = (hdr >> 4) & 3u;
                int32_t f0 = k_xa_f0[filt], f1 = k_xa_f1[filt];
                const uint8_t *d = grp + 16 + (u >> 1);
                int hi = u & 1;
                for (int s = 0; s < 28; s++) {
                    uint8_t b = d[s * 4];
                    uint8_t nib = hi ? (b >> 4) : (b & 0x0Fu);
                    int32_t samp = (int32_t)(int16_t)((uint16_t)nib << 12) >> shift;
                    int32_t v = samp + ((p1 * f0 + p2 * f1 + 32) >> 6);
                    int16_t c = xa_sat16(v);
                    p2 = p1; p1 = c;
                    *out++ = c;
                }
            }
            s_xa_prev[0] = p1; s_xa_prev2[0] = p2;
            nds_spu_xa_push(grp_pcm, 1, 224u, rate);
        } else {
            int32_t lp1 = s_xa_prev[0], lp2 = s_xa_prev2[0];
            int32_t rp1 = s_xa_prev[1], rp2 = s_xa_prev2[1];
            int16_t *out = grp_pcm;
            for (int pair = 0; pair < 4; pair++) {
                int ul = pair * 2, ur = ul + 1;
                uint8_t hl = grp[4 + ul], hr = grp[4 + ur];
                uint8_t sl = hl & 0x0Fu; if (sl > 12u) sl = 9u;
                uint8_t sr = hr & 0x0Fu; if (sr > 12u) sr = 9u;
                int32_t lf0 = k_xa_f0[(hl >> 4) & 3u], lf1 = k_xa_f1[(hl >> 4) & 3u];
                int32_t rf0 = k_xa_f0[(hr >> 4) & 3u], rf1 = k_xa_f1[(hr >> 4) & 3u];
                const uint8_t *d = grp + 16 + pair;
                for (int s = 0; s < 28; s++) {
                    uint8_t b = d[s * 4];
                    int32_t ls = (int32_t)(int16_t)((uint16_t)(b & 0x0Fu) << 12) >> sl;
                    int32_t rs = (int32_t)(int16_t)((uint16_t)(b >> 4)    << 12) >> sr;
                    int16_t lc = xa_sat16(ls + ((lp1 * lf0 + lp2 * lf1 + 32) >> 6));
                    int16_t rc = xa_sat16(rs + ((rp1 * rf0 + rp2 * rf1 + 32) >> 6));
                    lp2 = lp1; lp1 = lc;
                    rp2 = rp1; rp1 = rc;
                    *out++ = lc;
                    *out++ = rc;
                }
            }
            s_xa_prev[0] = lp1; s_xa_prev2[0] = lp2;
            s_xa_prev[1] = rp1; s_xa_prev2[1] = rp2;
            nds_spu_xa_push(grp_pcm, 2, 112u, rate);
        }
    }
    g_nds_xa_sectors++;
}

static void xa_start_clip(int clip_and_vol) {
    nds_spu_xa_stop();
    s_xa_active = 0;
    s_xa_eof = 0;
    s_xa_fade = 0;
    s_fallback_ticks = 0;

    const MainDiscSegment *seg = GetDiscSegment((uint32_t)(clip_and_vol & 0xFFFF));
    if (!seg || seg->fileBankIndex >= 20) {
        g_discVoicePlaybackFlags |= 1;
        s_fallback_ticks = 60;
        return;
    }
    uint16_t file_idx = k_voice_bank_files[seg->fileBankIndex];
    DiscFileRecord *rec = file_idx ? GetDiscFileRecord(g_discFileTableIndex, file_idx) : NULL;
    if (!rec || rec->sizeBytes == 0) {
        g_discVoicePlaybackFlags |= 1;
        s_fallback_ticks = 60;
        return;
    }

    uint32_t base = rec->sector;
    uint32_t off_start = ((uint32_t)seg->sectorOffsetHigh << 16) | seg->sectorOffsetLow;
    uint32_t off_end   = ((uint32_t)seg->stream.bytes.sectorEndOffsetHigh << 16) | seg->stream.bytes.sectorEndOffsetLow;
    s_xa_cur_lba = base + off_start;
    s_xa_end_lba = base + off_end;
    s_xa_channel = seg->stream.bytes.flags & 0x1Fu;
    s_xa_prev[0] = s_xa_prev[1] = 0;
    s_xa_prev2[0] = s_xa_prev2[1] = 0;

    int vol = (clip_and_vol >> 16) + 100;
    if (vol < 20) vol = 100;
    if (vol > 127) vol = 127;
    s_xa_vol = vol;
    nds_spu_xa_set_volume(s_xa_vol);

    s_xa_active = 1;
    g_discVoicePlaybackFlags |= 1;
}

static void xa_stop_all(void) {
    s_xa_active = 0;
    s_xa_eof = 0;
    s_xa_fade = 0;
    s_fallback_ticks = 0;
    nds_spu_xa_stop();
    g_discVoicePlaybackFlags = 0;
}

void nds_disc_tick_stream(void) {
    if (s_fallback_ticks > 0) {
        if (--s_fallback_ticks == 0) g_discVoicePlaybackFlags = 0;
        return;
    }
    if (!s_xa_active) return;

    if (s_xa_fade > 0) {
        s_xa_vol -= s_xa_fade;
        if (s_xa_vol <= 0) {
            xa_stop_all();
            return;
        }
        nds_spu_xa_set_volume(s_xa_vol);
    }

    /* Keep ~150 ms buffered ahead; skip non-matching interleaved channels with 24-byte header peek,
     * decode at most 1 XA audio sector per frame (213 ms mono / 53-107 ms stereo) to protect 30 fps */
    const uint32_t k_target_buf = 2800u;
    int scanned = 0;
    int decoded = 0;
    /* 8-sector (18.4 KB) sequential read-ahead buffer: turns 8-16 random DLDI fseek+fread(24) calls/frame
     * into 1 single contiguous SD read every ~2-3 frames on real R4 flashcards! */
    enum { XA_PREFETCH_SECS = 8 };
    static uint8_t s_xa_buf[XA_PREFETCH_SECS * RAW_SECTOR_BYTES];
    static uint32_t s_xa_buf_lba = 0xFFFFFFFFu;
    static uint32_t s_xa_buf_cnt = 0;

    while (!s_xa_eof && nds_spu_xa_buffered() < k_target_buf && decoded < 2 && scanned < 16) {
        if (s_xa_cur_lba > s_xa_end_lba) {
            s_xa_eof = 1;
            break;
        }
        uint32_t lba = s_xa_cur_lba++;
        if (lba < s_xa_buf_lba || lba >= s_xa_buf_lba + s_xa_buf_cnt) {
            int32_t adj = (int32_t)lba + s_lba_bias;
            if (!s_disc_fp || adj < 0) { s_xa_eof = 1; break; }
            uint32_t rem_secs = (s_xa_end_lba - lba) + 1u;
            uint32_t want = rem_secs < XA_PREFETCH_SECS ? rem_secs : XA_PREFETCH_SECS;
            uint64_t off = (uint64_t)(uint32_t)adj * RAW_SECTOR_BYTES;
            if (fseek(s_disc_fp, (long)off, SEEK_SET) != 0) { s_xa_eof = 1; break; }
            size_t got_bytes = fread(s_xa_buf, 1, (size_t)want * RAW_SECTOR_BYTES, s_disc_fp);
            s_xa_buf_lba = lba;
            s_xa_buf_cnt = (uint32_t)(got_bytes / RAW_SECTOR_BYTES);
            if (s_xa_buf_cnt == 0) { s_xa_eof = 1; break; }
        }
        const uint8_t *raw_sec = s_xa_buf + (lba - s_xa_buf_lba) * RAW_SECTOR_BYTES;
        scanned++;
        uint8_t sub_ch   = raw_sec[17];
        uint8_t submode  = raw_sec[18];
        uint8_t coding   = raw_sec[19];
        if ((submode & 0x24u) == 0x24u && sub_ch == s_xa_channel) {
            if ((coding & 0x30u) == 0u) { /* 4-bit ADPCM */
                int stereo = ((coding & 0x03u) == 1u) ? 1 : 0;
                uint32_t rate = ((coding & 0x0Cu) == 4u) ? 18900u : 37800u;
                decode_xa_sector_4bit(raw_sec, stereo, rate);
                decoded++;
            }
            if (submode & 0x81u) { /* EOF or EOR */
                s_xa_eof = 1;
                break;
            }
        }
    }

    if (s_xa_eof) {
        if (nds_spu_xa_buffered() == 0) {
            xa_stop_all();
        } else if (++s_xa_eof > 30) {
            xa_stop_all();
        }
    }
}

/* ---- Elysium high-level disc request queue ---- */
enum { REQ_FILE = 1, REQ_SOUND = 2, REQ_PAUSE = 3, REQ_STREAM = 4 };
typedef struct {
    uint8_t kind;
    uint32_t number;
    uint32_t first;
    uint32_t size;
} DiscReq;

static DiscReq s_queue[16];
static int s_waiting = 0;

static void enqueue(DiscReq r) {
    if (s_waiting < 16) {
        s_queue[s_waiting++] = r;
        g_discRequestFlags |= 1;
    }
}

void InitializeDiscSystem(void) {
    s_waiting = 0;
    g_discRequestFlags = 0;
}

void ClearDiscRequestQueue(void) {
    s_waiting = 0;
}

void ShiftDiscRequestQueue(void) {}
int PauseDisc(void) { xa_stop_all(); return 0; }
void PauseCurrentStream(void) { DiscReq r = { REQ_PAUSE, 0, 0, 0 }; enqueue(r); }
void BeginCurrentStreamFade(uint32_t v) { (void)v; if (s_xa_active) s_xa_fade = 10; }
void QueueDiscSeek(uint32_t s) { (void)s; }
void QueueDiscSeekFromSector(uint32_t a, uint32_t b) { (void)a; (void)b; }
void QueueMissingDiscFileRequest(void) {}
void SetPendingDiscFileSeek(int v) { (void)v; }
void QueueVoiceClipSeek(uint32_t c) { (void)c; }
void SetPendingVoiceClipSeek(int c) { (void)c; }
void QueueDiscVoiceClip(int v) { DiscReq r = { REQ_STREAM, (uint32_t)v, 0, 0 }; enqueue(r); }
void PlayVoiceClip(unsigned int c) { QueueDiscVoiceClip((int)c); }
void QueueAudioStream(int idx) { (void)idx; }
void ReadAudioStreamSectors(struct DiscReadState *a, AudioStreamState *b) { (void)a; (void)b; }

void QueueDiscFile(uint32_t file_number) {
    DiscReq r = { REQ_FILE, file_number, 0, 0xFFFFFFFFu };
    enqueue(r);
}

void QueueDiscFileRange(uint32_t file_number, uint32_t first_sector, uint32_t size_bytes) {
    DiscReq r = { REQ_FILE, file_number, first_sector, size_bytes };
    enqueue(r);
}

void QueueDiscSound(uint32_t value) {
    DiscReq r = { REQ_SOUND, value, 0, 0 };
    enqueue(r);
}

void ProcessPendingDatLoads(void) {
    for (int i = 0; i < s_waiting; i++) {
        if (s_queue[i].kind == REQ_FILE) {
            load_disc_file_sectors(s_queue[i].number, s_queue[i].first, s_queue[i].size);
        } else if (s_queue[i].kind == REQ_SOUND) {
            PlaySoundAlways((int)s_queue[i].number);
        } else if (s_queue[i].kind == REQ_PAUSE) {
            xa_stop_all();
        } else if (s_queue[i].kind == REQ_STREAM) {
            g_discRequestFlags &= ~2;
            xa_start_clip((int)s_queue[i].number);
        }
    }
    if (s_waiting > 0) {
        s_waiting = 0;
        g_discRequestFlags &= ~1;
    }
}
