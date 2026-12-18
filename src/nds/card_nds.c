#include "game_platform/game_prefix.h"
/* Memory Card shim for MML2-NDS: stores 3072-byte MML2 saves in fat:/mml2/save1.dat..save10.dat.
 * Matches Elysium's exact MainMemoryCardState* signatures & return conventions. */
#include "nds_port.h"
#include "main_memory_card.h"
#include "main_memory_card_file_list.h"
#include "main_memory_card_io.h"
#include "main_memory_card_operation.h"
#include "main_flow_save_scan.h"
#include "load_game_menu.h"
#include "game_globals.h"

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>

#define MML2_SAVE_SIZE 3072u
#define MML2_MAX_SLOTS 10

static uint8_t s_used[MML2_MAX_SLOTS];
static uint8_t s_scanned = 0;
static int s_transfer_ok = 1;

static void save_path(int slot, char *out, size_t n) {
    snprintf(out, n, "fat:/mml2/save%d.dat", slot + 1);
}

static int scan_slots_internal(void) {
    int count = 0;
    for (int i = 0; i < MML2_MAX_SLOTS; i++) {
        char p[64];
        save_path(i, p, sizeof(p));
        FILE *fp = fopen(p, "rb");
        if (fp) {
            s_used[i] = 1;
            fclose(fp);
            count++;
        } else {
            s_used[i] = 0;
        }
    }
    s_scanned = 1;
    return count;
}

void nds_card_init(void) {
    memset(s_used, 0, sizeof(s_used));
    s_scanned = 0;
    mkdir("fat:/mml2", 0777);
    g_memoryCardStatus = 1;
}

void InitializeMemoryCardSystem(void) {
    nds_card_init();
}

uint32_t CheckMemoryCard(MainMemoryCardState *state) {
    if (state) {
        state->flags = MEMORY_CARD_SOFTWARE_DONE | MEMORY_CARD_HARDWARE_DONE;
    }
    g_memoryCardStatus = 1; /* card present & formatted */
    return 1;
}

int FormatMemoryCard(const MainMemoryCardState *state) {
    (void)state;
    mkdir("fat:/mml2", 0777);
    g_memoryCardStatus = 1;
    return 1;
}

int ScanMemoryCardSaveFiles(MainMemoryCardState *state, struct DIRENTRY *entries) {
    (void)entries;
    int count = scan_slots_internal();
    if (state) {
        uint16_t mask = 0;
        for (int i = 0; i < MML2_MAX_SLOTS && i < 16; i++) {
            if (s_used[i]) mask |= (uint16_t)(1u << i);
        }
        state->fileCount = (uint8_t)count;
        state->fileSlots = mask;
        state->blocksUsed = (uint16_t)count;
    }
    g_memoryCardStatus = 1;
    return count;
}

int SaveSlotUsed(int slot) {
    if (!s_scanned) scan_slots_internal();
    if (slot < 0 || slot >= MML2_MAX_SLOTS) return 0;
    return s_used[slot] != 0;
}

int HighestSaveSlot(void) {
    if (!s_scanned) scan_slots_internal();
    for (int i = MML2_MAX_SLOTS - 1; i >= 0; i--) {
        if (s_used[i]) return i;
    }
    return -1;
}

long BeginSaveFileRead(MainMemoryCardState *state, int slot, void *buffer, long size) {
    (void)state;
    if (slot < 0 || slot >= MML2_MAX_SLOTS || !buffer || size <= 0) {
        s_transfer_ok = 0;
        return -1;
    }
    char p[64];
    save_path(slot, p, sizeof(p));
    FILE *fp = fopen(p, "rb");
    if (!fp) {
        s_transfer_ok = 0;
        return -1;
    }
    size_t want = ((size_t)size < MML2_SAVE_SIZE) ? (size_t)size : MML2_SAVE_SIZE;
    size_t got = fread(buffer, 1, want, fp);
    fclose(fp);
    if (got == 0) {
        s_transfer_ok = 0;
        return -1;
    }
    s_transfer_ok = 1;
    return (long)got;
}

int BeginSaveFileWrite(MainMemoryCardState *state, int slot, void *buffer, int size) {
    (void)state;
    if (slot < 0 || slot >= MML2_MAX_SLOTS || !buffer || size <= 0) {
        s_transfer_ok = 0;
        return -1;
    }
    mkdir("fat:/mml2", 0777);
    char p[64];
    save_path(slot, p, sizeof(p));
    FILE *fp = fopen(p, "wb");
    if (!fp) {
        s_transfer_ok = 0;
        return -1;
    }
    size_t want = ((size_t)size < MML2_SAVE_SIZE) ? (size_t)size : MML2_SAVE_SIZE;
    size_t put = fwrite(buffer, 1, want, fp);
    fflush(fp);
    fclose(fp);
    if (put == want) {
        s_used[slot] = 1;
        s_scanned = 1;
        s_transfer_ok = 1;
        return 0;
    }
    s_transfer_ok = 0;
    return -1;
}

long ReadSaveFileBytes(const MainMemoryCardState *state, int slot, void *buffer, long size) {
    (void)state;
    if (slot < 0 || slot >= MML2_MAX_SLOTS || !buffer || size <= 0) return -1;
    char p[64];
    save_path(slot, p, sizeof(p));
    FILE *fp = fopen(p, "rb");
    if (!fp) return -1;
    size_t want = ((size_t)size < MML2_SAVE_SIZE) ? (size_t)size : MML2_SAVE_SIZE;
    size_t got = fread(buffer, 1, want, fp);
    fclose(fp);
    return (long)got;
}

uint32_t FinishMemoryCardTransfer(const MainMemoryCardState *state) {
    (void)state;
    return s_transfer_ok ? 1u : 0u;
}
