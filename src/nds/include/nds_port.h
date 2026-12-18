#ifndef MML2_NDS_PORT_H
#define MML2_NDS_PORT_H

#include <stdint.h>
#include <stddef.h>

/* Memory & diagnostics */
uint32_t nds_free_heap_bytes(void);
void nds_fatal(const char *fmt, ...);
void nds_log(const char *fmt, ...);

/* Subsystems */
void nds_gpu_init(void);
void nds_gpu_begin_frame(void);
void nds_gpu_present_frame(void);
void nds_gpu_upload_rect(int x, int y, int w, int h, const uint16_t *pixels);

int  nds_disc_init(void);
int  nds_disc_available(void);
const char *nds_disc_path(void);

void nds_pad_init(void);
void nds_pad_poll(void);

void nds_spu_init(void);
void nds_spu_tick(void);
void nds_spu_reclaim(uint32_t min_free_bytes);

/* XA audio ring player (DS channels 14 & 15) */
void nds_spu_xa_push(const int16_t *pcm, int channels, uint32_t frames, uint32_t rate);
void nds_spu_xa_stop(void);
uint32_t nds_spu_xa_buffered(void);
void nds_spu_xa_set_volume(int vol_percent);

extern uint32_t g_nds_spu_kon;
extern uint32_t g_nds_spu_pages;
extern uint32_t g_nds_xa_sectors;

void nds_card_init(void);

void nds_coro_init(void);

/* Game entry points (from src/nds/main_nds.c) */
void mml2_game_start(void);
void mml2_game_frame(void);

#endif
