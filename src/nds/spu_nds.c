/* PS1 libspu / SPU audio shim for MML2-NDS (Milestone 1: clean state tracking + libnds soundEnable). */
#include "nds_port.h"
#include "nds_sdk.h"

#include <stdint.h>
#include <string.h>

static uint32_t s_key_on_mask = 0;

void nds_spu_init(void) {
    soundEnable();
    s_key_on_mask = 0;
}

void nds_spu_tick(void) {}

void SpuInit(void) { nds_spu_init(); }
void SpuQuit(void) {}
long SpuSetTransferMode(long mode) { return mode; }
long SpuIsTransferCompleted(long flag) { (void)flag; return 1; }
void SpuSetCommonAttr(void *attr) { (void)attr; }
void SpuSetVoiceAttr(void *attr) { (void)attr; }
void SpuNSetVoiceAttr(int vnum, void *attr) { (void)vnum; (void)attr; }
void SpuSetVoiceVolume(int vnum, short l, short r) { (void)vnum; (void)l; (void)r; }
void SpuSetVoicePitch(int vnum, unsigned short pitch) { (void)vnum; (void)pitch; }
void SpuSetVoiceStartAddr(int vnum, unsigned long addr) { (void)vnum; (void)addr; }
void SpuSetVoiceADSRAttr(int vnum, unsigned short ar, unsigned short dr, unsigned short sr, unsigned short rr, unsigned short sl, long am, long sm, long rm) {
    (void)vnum; (void)ar; (void)dr; (void)sr; (void)rr; (void)sl; (void)am; (void)sm; (void)rm;
}
void SpuSetKey(long on_off, unsigned long voice_bit) {
    if (on_off) s_key_on_mask |= (uint32_t)voice_bit;
    else        s_key_on_mask &= ~(uint32_t)voice_bit;
}
void SpuRGetAllKeysStatus(long min, long max, char *status) {
    if (!status) return;
    for (long i = min; i <= max; i++) {
        status[i - min] = (s_key_on_mask & (1u << i)) ? 1 : 0;
    }
}
long SpuSetReverb(long on_off) { return on_off; }
long SpuReserveReverbWorkArea(long on_off) { return on_off; }
long SpuClearReverbWorkArea(long mode) { (void)mode; return 0; }
long SpuSetReverbModeParam(void *attr) { (void)attr; return 0; }
void SpuSetReverbModeDepth(short l, short r) { (void)l; (void)r; }
unsigned long SpuSetReverbVoice(long on_off, unsigned long voice_bit) { (void)on_off; return voice_bit; }

void *SpuStInit(long mode) { (void)mode; static uint8_t s_st[64]; return s_st; }
long SpuStQuit(void) { return 0; }
long SpuStTransfer(long flag, unsigned long voice_bit) { (void)flag; (void)voice_bit; return 0; }
void *SpuStSetPreparationFinishedCallback(void *func) { return func; }
void *SpuStSetTransferFinishedCallback(void *func) { return func; }
void *SpuStSetStreamFinishedCallback(void *func) { return func; }

void InitializeAudioTimer(void) {}
void StartStreamChannel(int ch, const void *data, uint32_t size) { (void)ch; (void)data; (void)size; }
void StartStreamWithFadeIn(int idx) { (void)idx; }
