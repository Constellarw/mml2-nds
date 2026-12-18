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

void nds_card_init(void);

void nds_coro_init(void);

/* Game entry points (from src/nds/game_loop_nds.c) */
void mml2_game_start(void);
void mml2_game_frame(void);

#endif
