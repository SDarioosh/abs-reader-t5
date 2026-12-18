/* The emulator's e-paper (CONFIG_RD_TARGET_QEMU): a do-nothing epdiy board, so the real
 * epdiy framebuffer and drawing code run, and the framebuffer dump that stands in for a
 * panel refresh (rd_qemu.h). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_rom_crc.h"
#include "mbedtls/base64.h"
#include "rd_epd.h"
#include "rd_qemu.h"

static void b_init(uint32_t epd_row_width, const EpdInitConfig *config)
{
    (void)epd_row_width;
    (void)config;
}

static void b_deinit(void)
{
}

static void b_set_ctrl(epd_ctrl_state_t *state, const epd_ctrl_state_t *const mask)
{
    (void)state;
    (void)mask;
}

static void b_power(epd_ctrl_state_t *state)
{
    (void)state;
}

static void b_set_vcom(int mv)
{
    (void)mv;
}

static float b_temperature(void)
{
    return 21.0f;
}

const EpdBoardDefinition rd_qemu_epd_board = {
    .init = b_init,
    .deinit = b_deinit,
    .set_ctrl = b_set_ctrl,
    .poweron = b_power,
    .poweroff = b_power,
    .set_vcom = b_set_vcom,
    .get_temperature = b_temperature,
};

/* PackBits-style: a control byte c < 128 is followed by c + 1 literal bytes; c >= 128 by one
 * byte repeated c - 126 times (2..129). */
static size_t rle(const uint8_t *in, size_t n, uint8_t *out)
{
    size_t i = 0, o = 0;
    while (i < n) {
        size_t run = 1;
        while (i + run < n && run < 129 && in[i + run] == in[i]) {
            run++;
        }
        if (run >= 2) {
            out[o++] = (uint8_t)(run + 126);
            out[o++] = in[i];
            i += run;
            continue;
        }
        size_t lit = 0;
        while (i + lit < n && lit < 128 &&
               !(i + lit + 1 < n && in[i + lit] == in[i + lit + 1])) {
            lit++;
        }
        if (lit == 0) {
            lit = 1;
        }
        out[o++] = (uint8_t)(lit - 1);
        memcpy(out + o, in + i, lit);
        o += lit;
        i += lit;
    }
    return o;
}

void rd_qemu_dump_fb(const char *tag)
{
    static unsigned seq;
    static uint8_t *enc;
    const size_t total = RD_EPD_W / 2 * RD_EPD_H;
    if (!rd_epd_ready()) {
        printf("QEMU-FB none (%s): the screen isn't running\n", tag);
        return;
    }
    if (!enc) {
        enc = malloc(total + total / 64 + 16); /* worst case: one control byte per 128 */
        if (!enc) {
            printf("QEMU-FB no memory\n");
            return;
        }
    }
    const uint8_t *fb = rd_epd_fb();
    const size_t n = rle(fb, total, enc);
    const uint32_t crc = esp_rom_crc32_le(0, fb, total);
    flockfile(stdout);
    seq++;
    printf("QEMU-FB BEGIN %u %s %d %d %d %08lx %u\n", seq, tag, RD_EPD_W, RD_EPD_H, rd_epd_rotation(),
           (unsigned long)crc, (unsigned)n);
    unsigned char line[200];
    for (size_t off = 0; off < n; off += 144) {
        const size_t k = n - off < 144 ? n - off : 144;
        size_t olen = 0;
        mbedtls_base64_encode(line, sizeof(line), &olen, enc + off, k);
        line[olen] = 0;
        printf("QFB %s\n", line);
    }
    printf("QEMU-FB END %u\n", seq);
    fflush(stdout);
    funlockfile(stdout);
}
