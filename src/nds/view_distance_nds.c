/* PS1-native view distance shim for MML2-NDS (replaces Elysium's 8.5 MB PC view_distance.c).
 * Uses the game's own g_orderingTableBuffers (0x1000 depths) and g_fileMemory packet areas. */
#include "game_platform/game_prefix.h"
#include "game_globals.h"
#include "main_game_loop.h"
#include "main_video.h"

#include <stdint.h>
#include <stddef.h>

int g_fartherView = 0;

uint32_t *SceneOrderingTable(int buffer) {
    return (uint32_t *)g_orderingTableBuffers[buffer & 1];
}

int SceneDepths(void) {
    return 0x1000;
}

const void *DrawingMemory(size_t *bytes) {
    if (bytes) *bytes = 0;
    return NULL;
}

void UseLargeDrawingAreas(void) {}
void ViewDistanceFrameStart(void) {}
int ViewDistance(int distance) { return distance; }
int DetailDistance(int distance) { return distance; }
int ModelTestDistance(int distance) { return distance; }
int ModelSideTest(int x, int offset, int span) { return (uint16_t)(x + offset) <= (uint16_t)span; }
int UseFullView(void) { return 0; }
void UseGameView(void) {}
int KeepModelMatrix(const struct Model *model) { (void)model; return 0; }
void PutBackModelMatrix(struct Model *model) { (void)model; }
int ViewScale256(int distance) { (void)distance; return 256; }
