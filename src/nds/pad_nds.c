/* PS1 DualShock / libpad shim for MML2-NDS.
 * Maps DS buttons + bottom-screen touch zones (L2 / R2 lock-on) to DualShock analog report. */
#include "nds_port.h"
#include "nds_sdk.h"

#include <stdint.h>
#include <string.h>

static uint8_t *s_buf[2] = { NULL, NULL };

void nds_pad_init(void) {
    s_buf[0] = NULL;
    s_buf[1] = NULL;
}

void nds_pad_poll(void) {
    scanKeys();
    uint32_t held = keysHeld();

    /* PS1 active-low 16-bit button word:
     * bit 0:Select, 1:L3, 2:R3, 3:Start, 4:Up, 5:Right, 6:Down, 7:Left,
     * bit 8:L2, 9:R2, 10:L1, 11:R1, 12:Triangle, 13:Circle, 14:Cross, 15:Square */
    uint16_t ps1 = 0xFFFFu;
    if (held & KEY_SELECT) ps1 &= ~(1u << 0);
    if (held & KEY_START)  ps1 &= ~(1u << 3);
    if (held & KEY_UP)     ps1 &= ~(1u << 4);
    if (held & KEY_RIGHT)  ps1 &= ~(1u << 5);
    if (held & KEY_DOWN)   ps1 &= ~(1u << 6);
    if (held & KEY_LEFT)   ps1 &= ~(1u << 7);
    if (held & KEY_L)      ps1 &= ~(1u << 10); /* L1: strafe left */
    if (held & KEY_R)      ps1 &= ~(1u << 11); /* R1: strafe right */
    if (held & KEY_X)      ps1 &= ~(1u << 12); /* Triangle: special weapon */
    if (held & KEY_A)      ps1 &= ~(1u << 14); /* Cross: jump / confirm */
    if (held & KEY_B)      ps1 &= ~(1u << 13); /* Circle: buster / cancel */
    if (held & KEY_Y)      ps1 &= ~(1u << 15); /* Square: interact / kick */

    /* Bottom-screen touch: left half = L2, right half = R2 (lock-on) */
    if (held & KEY_TOUCH) {
        touchPosition tp;
        touchRead(&tp);
        if (tp.px < 128) ps1 &= ~(1u << 8);  /* L2 */
        else             ps1 &= ~(1u << 9);  /* R2 */
    }

    if (s_buf[0]) {
        s_buf[0][0] = 0x00; /* status OK */
        s_buf[0][1] = 0x73; /* DualShock analog mode (6 halfwords) */
        s_buf[0][2] = (uint8_t)(ps1 & 0xFFu);
        s_buf[0][3] = (uint8_t)(ps1 >> 8);
        s_buf[0][4] = 0x80; /* RX center */
        s_buf[0][5] = 0x80; /* RY center */
        s_buf[0][6] = 0x80; /* LX center */
        s_buf[0][7] = 0x80; /* LY center */
    }
    if (s_buf[1]) {
        s_buf[1][0] = 0xFF; /* disconnected */
        s_buf[1][1] = 0x00;
    }
}

void PadInitDirect(unsigned char *pad1, unsigned char *pad2) {
    s_buf[0] = pad1;
    s_buf[1] = pad2;
    nds_pad_poll();
}

void PadStartCom(void) {}

int PadGetState(int port) {
    return (port == 0) ? 6 : 0; /* PadStateStable = 6 */
}

int PadInfoMode(int port, int term, int offs) {
    (void)port; (void)offs;
    if (term == 1) return 7; /* analog */
    if (term == 2) return 2;
    return 1;
}

int PadSetMainMode(int socket, int offs, int lock) {
    (void)socket; (void)offs; (void)lock;
    return 1;
}

void PadSetAct(int port, unsigned char *data, int len) {
    (void)port; (void)data; (void)len;
}

int PadSetActAlign(int port, unsigned char *data) {
    (void)port; (void)data;
    return 1;
}

void UsePlayerControls(uint16_t *buttons) { (void)buttons; }
