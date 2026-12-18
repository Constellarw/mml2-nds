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
    RunCooperativeTasks();
    ProcessPendingDatLoads();
    CommitDirtyVramStagingRows();
    UpdateAudioSequenceEngine();
    UpdateVibration();
    UpdateMessageSystem();
    load_palette_strips();
    g_frameCounter++;

    DrawBuffer *built = g_currentDrawBuffer;
    UpdateScreenFadeOverlay();
    nds_gpu_begin_frame();
    if (g_freezeDisplay == 0) {
        PutDispEnv(&built->display);
        PutDrawEnv(&built->draw);
        /* Walk the main scene ordering table (depth = SceneDepths()-1 down to 0)
         * and the buffer's root ordering table (index 7 down to 0). */
        DrawOTag(&g_orderingTable[SceneDepths() - 1]);
        DrawOTag(&built->orderingTable[7]);
    }
    g_drawBufferIndex ^= 1;
    nds_gpu_present_frame();
}

int main(void) {

    /* Sub screen: diagnostic text console; Main screen: 3D GX engine */
    videoSetModeSub(MODE_0_2D);
    vramSetBankH(VRAM_H_SUB_BG);
    consoleInit(NULL, 0, BgType_Text4bpp, BgSize_T_256x256, 15, 0, false, true);

    printf("MML2-NDS (DS Mode 4MB)\n");
    printf("----------------------\n");

    int fat_ok = fatInitDefault();
    int nitro_ok = nitroFSInit(NULL);
    printf("FAT: %s  NitroFS: %s\n", fat_ok ? "OK" : "NO", nitro_ok ? "OK" : "NO");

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
    while (1) {
        mml2_game_frame();
        if (g_frameCounter <= 10 || g_frameCounter - last_print >= 30) {
            last_print = g_frameCounter;
            printf("\x1b[12;0HFrame:%5lu St:%02X Ov:%-6s\n",
                   (unsigned long)g_frameCounter,
                   (unsigned)g_gameplayState.location.bytes.stage,
                   nds_ovl_active_id(MML2_OVL_STAGE));
            printf("Heap: %4u KB  Mode:%u\n",
                   (unsigned)(nds_free_heap_bytes() >> 10),
                   (unsigned)g_gameplayState.gameMode);
        }
    }
    return 0;
}
