#include <stdint.h>
#include "game_platform/game_prefix.h"
/* MML2-NDS main entry point (Nintendo DS mode: ARM9 67 MHz, 4 MB RAM, R4 flashcard).
 * Reuses Elysium's native C memory model (no 2 MB ps1ram arena) + dynamic .dsl overlays. */
#include "nds_port.h"
#include "nds_ovl.h"
#include "nds_sdk.h"

#include "frame_counter.h"
#include "game_globals.h"
#include "main_draw_commands.h"
#include "main_game_loop.h"
#include "main_video.h"
#include "libgpu.h"
#include "main_vram_staging.h"
#include "main_vram_upload.h"
#include "render_data.h"
#include "game_functions.h"
#include "draw_env.h"
#include "area_door.h"
#include "message_window.h"
#include "gameplay_state.h"
#include "event_scene.h"
#include "screen_fade_state.h"
#include "dialogue_event.h"
#include "message_data.h"
#include "main_disc_requests.h"
extern uint32_t g_nds_ovl_loads;
#include "audio_sequence_engine.h"
#include "main_thread_scheduler.h"
#include "controller.h"

#include <fat.h>
#include <filesystem.h>
#include <malloc.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern char __end__[];
extern void ReadControllers(void);
extern void ContinueDoorArrival(void);
extern DRAWENV *PutDrawEnv(DRAWENV *env);
extern void DrawOTag(void *p);
extern char __eheap_end[];

uint32_t nds_free_heap_bytes(void) {
    struct mallinfo mi = mallinfo();
    uintptr_t cur_brk = (uintptr_t)sbrk(0);
    uintptr_t heap_end = (uintptr_t)__eheap_end;
    uint32_t unallocated = (heap_end > cur_brk) ? (uint32_t)(heap_end - cur_brk) : 0u;
    return unallocated + (uint32_t)mi.fordblks;
}

void nds_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    putchar('\n');
    va_end(ap);
}

void nds_fatal(const char *fmt, ...) {
    consoleDemoInit();
    printf("\x1b[2J\x1b[0;0H");
    printf("MML2-NDS FATAL ERROR\n");
    printf("====================\n\n");
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n\nFree heap: %u KB\n", (unsigned)(nds_free_heap_bytes() >> 10));
    printf("Stage ovl: %s\n", nds_ovl_active_id(MML2_OVL_STAGE));
    while (1) {
        swiWaitForVBlank();
    }
    exit(1);
}

static void load_palette_strips(void) {
    uint16_t *const upper = &g_mainVramStagingBuffers.committed[0];
    uint16_t *const lower = &g_mainVramStagingBuffers.committed[2048];
    if (g_skipUpperVramStrip == 0 && g_screenMode == 0) {
        LoadImage(&g_mainVramUploadRects[0], (unsigned long *)upper);
    }
    LoadImage(&g_mainVramUploadRects[1], (unsigned long *)lower);
}

extern void nds_disc_tick_stream(void);
extern uint32_t g_nds_last_polys;
extern uint32_t g_nds_last_verts;
extern uint32_t g_nds_last_tex_drops;
extern uint32_t g_nds_last_cap_drops;
extern uint32_t g_nds_vblanks;
extern uint32_t g_nds_loadimg_calls;
extern uint32_t g_nds_loadimg_px;
static uint32_t s_prof_coop, s_prof_msg, s_prof_pal, s_prof_draw, s_prof_pres;
static uint32_t s_prof_aux;
extern volatile uint32_t g_nds_spu_irq_clk;
static inline uint32_t prof_now(void) {
    uint32_t vb1 = g_nds_vblanks;
    uint32_t vc = (uint32_t)REG_VCOUNT;
    uint32_t vb2 = g_nds_vblanks;
    if (vb1 != vb2) vc = (uint32_t)REG_VCOUNT;
    uint32_t off = (vc >= 192u) ? (vc - 192u) : (vc + 71u);
    return vb2 * 263u + off;
}
int nds_current_stage_id(void) { return (int)g_gameplayState.location.bytes.stage; }

void mml2_game_start(void) {
    UseLargeDrawingAreas();
    InitializeGameRuntime();
    g_mainFlowStateAll = 0;
    CreateCooperativeTask(0, MainFlowTaskLoop);
}

void mml2_game_frame(void) {
    CommitDirtyVramStagingRows();
    g_currentDrawBuffer = &g_drawBuffers[g_drawBufferIndex];
    g_orderingTable = SceneOrderingTable(g_drawBufferIndex);

    ClearOTagR((unsigned long *)g_currentDrawBuffer->orderingTable, 8);
    ClearOTagR((unsigned long *)g_orderingTable, SceneDepths());
    ClearOTagR((unsigned long *)g_playerOrderingTables[g_drawBufferIndex], 512);

    g_nextPacket = (uint32_t *)g_primPacketAreas[g_primPacketBank][g_drawBufferIndex];
    g_nextEffectPacket = (uint32_t *)(MAIN_EFFECT_PACKET_BASE + g_drawBufferIndex * MAIN_EFFECT_PACKET_AREA_SIZE);

    ViewDistanceFrameStart();
    nds_pad_poll();
    ReadControllers();
    PollBothControllerStates();
    ContinueDoorArrival();
    uint32_t t0 = prof_now();
    RunCooperativeTasks();
    uint32_t t0b = prof_now();
    ProcessPendingDatLoads();
    nds_disc_tick_stream();
    CommitDirtyVramStagingRows();
    UpdateAudioSequenceEngine();
    nds_spu_tick();
    UpdateVibration();
    uint32_t t1 = prof_now();
    UpdateMessageSystem();
    uint32_t t2 = prof_now();
    load_palette_strips();
    uint32_t t3 = prof_now();
    g_frameCounter++;

    DrawBuffer *built = g_currentDrawBuffer;
    UpdateScreenFadeOverlay();
    nds_gpu_begin_frame();
    if (g_freezeDisplay == 0) {
        PutDispEnv(&built->display);
        PutDrawEnv(&built->draw);
        DrawOTag(&built->orderingTable[7]);
    }
    nds_spu_tick();
    uint32_t t4 = prof_now();
    g_drawBufferIndex ^= 1;
    nds_gpu_present_frame();
    nds_spu_tick();
    uint32_t t5 = prof_now();
    s_prof_coop += t0b - t0;
    s_prof_aux  += t1 - t0b;
    s_prof_msg  += t2 - t1;
    s_prof_pal  += t3 - t2;
    s_prof_draw += t4 - t3;
    s_prof_pres += t5 - t4;
}

/* Debug telemetry only: message-box script pointers can hold non-pointer values
 * (e.g. 0x00078CFD during the St:02 opening), and dereferencing them data-aborts the ARM9. */
static unsigned nds_script_byte(const uint8_t *p, unsigned i) {
    uintptr_t a = (uintptr_t)p;
    if (!p) return 0xFFu;
    if (!((a >= 0x02000000u && a < 0x02400000u) || (a >= 0x02FF0000u && a < 0x03000000u) ||
          (a >= 0x01000000u && a < 0x01008000u))) return 0xEEu;
    return (unsigned)p[i];
}

int main(void) {
    defaultExceptionHandler();

    /* Sub screen: diagnostic text console; Main screen: 3D GX engine */
    videoSetModeSub(MODE_0_2D);
    vramSetBankH(VRAM_H_SUB_BG);
    consoleInit(NULL, 0, BgType_Text4bpp, BgSize_T_256x256, 15, 0, false, true);

    printf("MML2-NDS (DS Mode 4MB)\n");
    printf("----------------------\n");

    int fat_ok = fatInitDefault();
    int nitro_ok = nitroFSInit(NULL);
    printf("FAT: %s  NitroFS: %s\n", fat_ok ? "OK" : "NO", nitro_ok ? "OK" : "NO");

    cpuStartTiming(2);
    nds_gpu_init();
    nds_spu_init();
    nds_pad_init();
    nds_card_init();
    nds_coro_init();
    nds_ovl_init();

    uint32_t free_kb = nds_free_heap_bytes() >> 10;
    printf("Free heap: %u KB\n", (unsigned)free_kb);
    printf("Static end: 0x%08lX\n", (unsigned long)(uintptr_t)__end__);

    if (nds_disc_init() != 0) {
        printf("\n[MISSING DISC IMAGE]\n\n");
        printf("Mega Man Legends 2 (US)\n");
        printf("SLUS-01140 not found!\n\n");
        printf("Copy raw single-track .bin to:\n");
        printf("  /mml2/mml2.bin\n");
        printf("and .dsl overlays to:\n");
        printf("  /mml2/ovl/*.dsl\n");
        while (1) {
            swiWaitForVBlank();
        }
        return 0;
    }

    printf("Disc: %s\n", nds_disc_path());
    printf("Starting game...\n");

    mml2_game_start();

    uint32_t last_print = 0;
    uint32_t last_vb = g_nds_vblanks;
    uint32_t last_ovl = g_nds_ovl_loads;
    uint32_t last_li = g_nds_loadimg_calls;
    uint32_t last_px = g_nds_loadimg_px;
    while (1) {
        mml2_game_frame();
        if (g_frameCounter <= 10 || g_frameCounter - last_print >= 15) {
            uint32_t df = g_frameCounter - last_print;
            uint32_t dvb = g_nds_vblanks - last_vb;
            uint32_t fps10 = (dvb > 0) ? ((df * 600u) / dvb) : 0u;
            last_print = g_frameCounter;
            last_vb = g_nds_vblanks;
            uint32_t dovl = g_nds_ovl_loads - last_ovl;
            last_ovl = g_nds_ovl_loads;
            printf("\x1b[12;0HFrame:%5lu St:%02X Ov:%-6s\n",
                   (unsigned long)g_frameCounter,
                   (unsigned)g_gameplayState.location.bytes.stage,
                   nds_ovl_active_id(MML2_OVL_STAGE));
            printf("Heap:%4uKB M:%u P:%4u %2u.%ufps\n",
                   (unsigned)(nds_free_heap_bytes() >> 10),
                   (unsigned)g_gameplayState.gameMode,
                   (unsigned)g_nds_last_polys,
                   (unsigned)(fps10 / 10u), (unsigned)(fps10 % 10u));
            printf("Fl:%08lX Ev:%u/%u/%u F:%u\n", (unsigned long)g_mainFlowStateAll, (unsigned)g_eventScene.phase, (unsigned)g_eventScene.step, (unsigned)g_eventScene.cueTime, (unsigned)g_screenFadeLevel);
            (void)last_li;
            (void)last_px;
            printf("P:%04X X:%d Z:%d L:%X   \n", (unsigned)g_controller0.held, (int)g_player.position.components.x.parts.units, (int)g_player.position.components.z.parts.units, (unsigned)g_player.controlLock);
            uint32_t n = df ? df : 1u;
            printf("M0:%X op:%u sc:%02X/%02X/%02X \n", (unsigned)GetMessageBoxStatus(0), (unsigned)g_messageBoxes[0].openPhase, nds_script_byte(g_messageBoxes[0].script, 0), nds_script_byte(g_messageBoxes[0].script, 1), nds_script_byte(g_messageBoxes[0].script, 2));
            uint32_t spu_clk = g_nds_spu_irq_clk; g_nds_spu_irq_clk = 0;
            uint32_t spu_sl = (uint32_t)(((uint64_t)spu_clk * 15734ULL) / 33513982ULL) / n;
            printf("T c:%lu x:%lu p:%lu d:%lu w:%lu s:%lu \n", (unsigned long)(s_prof_coop/n), (unsigned long)(s_prof_aux/n), (unsigned long)(s_prof_pal/n), (unsigned long)(s_prof_draw/n), (unsigned long)(s_prof_pres/n), (unsigned long)spu_sl);
            printf("VF:%X V:%4lu TD:%lu CD:%lu O:%lu \n", (unsigned)g_discVoicePlaybackFlags, (unsigned long)g_nds_last_verts, (unsigned long)g_nds_last_tex_drops, (unsigned long)g_nds_last_cap_drops, (unsigned long)dovl);
            extern uint32_t g_nds_spu_pages, g_nds_spu_kon, g_nds_spu_drops, g_playingStreamChannels;
            extern uint32_t g_nds_bgm_kon, g_nds_sfx_kon, g_nds_bgm_maxv, g_nds_bgm_maxp, g_nds_bgm_addr, g_nds_bgm_rate;
            printf("SPU P:%3lu B:%lu S:%lu D:%lu M:%X \n", (unsigned long)g_nds_spu_pages, (unsigned long)g_nds_bgm_kon, (unsigned long)g_nds_sfx_kon, (unsigned long)g_nds_spu_drops, (unsigned)g_playingStreamChannels);
            (void)g_nds_bgm_maxp; (void)g_nds_bgm_addr; (void)g_nds_bgm_rate;
            s_prof_coop = s_prof_aux = s_prof_msg = s_prof_pal = s_prof_draw = s_prof_pres = 0;
        }
    }
    return 0;
}
