/* Memory Card shim for MML2-NDS: stores 3072-byte MML2 saves in fat:/mml2/save1.dat..save10.dat. */
#include "nds_port.h"

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>

#define MML2_SAVE_SIZE 3072u
#define MML2_MAX_SLOTS 10

static uint8_t s_used[MML2_MAX_SLOTS];
static uint8_t s_buf[MML2_SAVE_SIZE];
static int s_transfer_ok = 1;

static void save_path(int slot, char *out, size_t n) {
    snprintf(out, n, "fat:/mml2/save%d.dat", slot + 1);
}

void nds_card_init(void) {
    memset(s_used, 0, sizeof(s_used));
    mkdir("fat:/mml2", 0777);
}

void InitializeMemoryCardSystem(void) {
    nds_card_init();
}

int CheckMemoryCard(int port) {
    (void)port;
    return 1; /* card present & formatted */
}

int FormatMemoryCard(int port) {
    (void)port;
    return 1;
}

int ScanMemoryCardSaveFiles(int port) {
    (void)port;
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
    return count;
}

int SaveSlotUsed(int slot) {
    if (slot < 0 || slot >= MML2_MAX_SLOTS) return 0;
    return s_used[slot] != 0;
}

int HighestSaveSlot(void) {
    for (int i = MML2_MAX_SLOTS - 1; i >= 0; i--) {
        if (s_used[i]) return i;
    }
    return -1;
}

int BeginSaveFileRead(int slot, void *dest, uint32_t size) {
    if (slot < 0 || slot >= MML2_MAX_SLOTS || !dest) { s_transfer_ok = 0; return 0; }
    char p[64];
    save_path(slot, p, sizeof(p));
    FILE *fp = fopen(p, "rb");
    if (!fp) { s_transfer_ok = 0; return 0; }
    size_t want = size < MML2_SAVE_SIZE ? size : MML2_SAVE_SIZE;
    size_t got = fread(s_buf, 1, want, fp);
    fclose(fp);
    memcpy(dest, s_buf, got);
    s_transfer_ok = (got > 0);
    return s_transfer_ok;
}

int BeginSaveFileWrite(int slot, const void *src, uint32_t size) {
    if (slot < 0 || slot >= MML2_MAX_SLOTS || !src) { s_transfer_ok = 0; return 0; }
    char p[64];
    save_path(slot, p, sizeof(p));
    FILE *fp = fopen(p, "wb");
    if (!fp) { s_transfer_ok = 0; return 0; }
    size_t want = size < MML2_SAVE_SIZE ? size : MML2_SAVE_SIZE;
    size_t put = fwrite(src, 1, want, fp);
    fclose(fp);
    if (put == want) {
        s_used[slot] = 1;
        s_transfer_ok = 1;
        return 1;
    }
    s_transfer_ok = 0;
    return 0;
}

int ReadSaveFileBytes(int slot, void *dest, uint32_t offset, uint32_t size) {
    if (slot < 0 || slot >= MML2_MAX_SLOTS || !dest) return 0;
    char p[64];
    save_path(slot, p, sizeof(p));
    FILE *fp = fopen(p, "rb");
    if (!fp) return 0;
    if (offset) fseek(fp, (long)offset, SEEK_SET);
    size_t got = fread(dest, 1, size, fp);
    fclose(fp);
    return got == size;
}

int FinishMemoryCardTransfer(void) {
    return s_transfer_ok ? 1 : -1;
}
