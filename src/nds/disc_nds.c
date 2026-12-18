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
        "fat:/mml2.bin",
        "sd:/mml2/mml2.bin",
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
                           uint32_t out_size, uint8_t *out, uint32_t out_cap) {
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
            if (--blocks_left == 0) return (int)out_pos;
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

        if (is_compressed_type(type) || type == CHUNK_COMPRESSED_IMAGE) {
            size_t tbl_bytes = rd16(raw + (type == CHUNK_COMPRESSED_IMAGE ? 0x24 : 0x10));
            unpacked = (uint8_t *)malloc(size + 32u);
            if (unpacked) {
                int got = mml2_decompress(raw, raw_bytes, CHUNK_HEADER_SIZE, tbl_bytes,
                                          CHUNK_HEADER_SIZE + tbl_bytes, size, unpacked, size + 32u);
                if (got >= 0) {
                    payload = unpacked;
                    payload_len = size;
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
            unpacked = (uint8_t *)malloc(tb + sb + 4u);
            if (unpacked && soff + sb <= raw_bytes) {
                memcpy(unpacked, raw + CHUNK_HEADER_SIZE, tb);
                memcpy(unpacked + tb, raw + soff, sb);
                payload = unpacked;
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
        sec_pos += sectors;
    }
}

/* ---- Elysium high-level disc request queue ---- */
enum { REQ_FILE = 1, REQ_SOUND = 2, REQ_PAUSE = 3, REQ_STREAM = 4 };
static int s_stream_ticks = 0;
void nds_disc_tick_stream(void) { if (s_stream_ticks > 0 && --s_stream_ticks == 0) g_discVoicePlaybackFlags = 0; }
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
int PauseDisc(void) { g_discVoicePlaybackFlags = 0; s_stream_ticks = 0; return 0; }
void PauseCurrentStream(void) { DiscReq r = { REQ_PAUSE, 0, 0, 0 }; enqueue(r); }
void BeginCurrentStreamFade(uint32_t v) { (void)v; if (s_stream_ticks > 2) s_stream_ticks = 2; }
void QueueDiscSeek(uint32_t s) { (void)s; }
void QueueDiscSeekFromSector(uint32_t a, uint32_t b) { (void)a; (void)b; }
void QueueMissingDiscFileRequest(void) {}
void SetPendingDiscFileSeek(int v) { (void)v; }
void QueueVoiceClipSeek(uint32_t c) { (void)c; }
void SetPendingVoiceClipSeek(int c) { (void)c; }
void QueueDiscVoiceClip(int v) { DiscReq r = { REQ_STREAM, (uint32_t)v, 0, 0 }; enqueue(r); }
void PlayVoiceClip(unsigned int c) { QueueDiscVoiceClip((int)c); }
void QueueAudioStream(int idx) { DiscReq r = { REQ_STREAM, (uint32_t)idx, 0, 0 }; enqueue(r); }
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
            g_discVoicePlaybackFlags = 0;
            s_stream_ticks = 0;
        } else if (s_queue[i].kind == REQ_STREAM) {
            g_discVoicePlaybackFlags |= 1;
            g_discRequestFlags &= ~2;
            s_stream_ticks = 120;
        }
    }
    if (s_waiting > 0) {
        s_waiting = 0;
        g_discRequestFlags &= ~1;
    }
}
