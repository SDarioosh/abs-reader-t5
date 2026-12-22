/* How the button task waits while no button is down (rd_board.c). Pure C; host-tested
 * (test/power).
 *
 * Polling the side button means an I2C read of the PCA9535 and a wake from light sleep every
 * BUTTON_POLL_MS, the reader's largest idle cost. The PCA9535 pulls its INT line (GPIO38,
 * 10K pull-up) low on any input change until a port is read, and BOOT is a plain GPIO, so
 * both can wake the chip instead: the task sleeps until one of them goes low, with a slow
 * safety-net poll (which also checks USB power).
 *
 * Nobody has seen yet how GPIO38 behaves on the T5 next to epdiy (which reads the expander
 * during every refresh), so the task keeps polling every BUTTON_POLL_MS until the line has
 * proved itself: BTN_INT_TRUST_AFTER wakes by it (each e-paper refresh toggles the panel
 * power-good input, so the first screens do it). A button found down by a safety-net poll
 * that INT didn't report, or an interrupt storm (more than BTN_STORM_MAX wakes in
 * BTN_STORM_WINDOW_MS with no button down), puts the task back to polling for good (until
 * reset). */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BUTTON_POLL_MS 100       /* polling, as before the interrupt was used */
#define BUTTON_HELD_POLL_MS 50   /* while a button is down: long-press timing, the release */
#define BUTTON_SAFETY_MS 2000    /* INT trusted: the safety net and the USB power check */
#define BTN_INT_TRUST_AFTER 2
#define BTN_STORM_MAX 40
#define BTN_STORM_WINDOW_MS 2000

typedef struct {
    uint32_t int_wakes;    /* wakes by the interrupt (any reason: a button, the panel) */
    uint32_t window_wakes; /* wakes by the interrupt with no button down, this window */
    int64_t window_start_ms;
    bool broken;           /* back to polling for good */
    uint8_t why;           /* BTN_BROKEN_* when broken */
} btn_idle_t;

enum { BTN_BROKEN_NONE, BTN_BROKEN_MISSED, BTN_BROKEN_STORM, BTN_BROKEN_STUCK };

/* The interrupt woke the task; button_down: what the read that followed found. */
void btn_idle_note_int(btn_idle_t *t, bool button_down, int64_t now_ms);

/* A wait ended by its timeout and the read found a button down. Only counts against the
 * line once it is trusted (before that the task polls fast anyway). */
void btn_idle_note_poll_found(btn_idle_t *t);

/* The line could not be armed (it sat low after a read of both ports) this many times in a
 * row: a line held low by something else. */
void btn_idle_note_unarmed(btn_idle_t *t, int in_a_row);

bool btn_idle_trusted(const btn_idle_t *t);

/* How long to wait for an interrupt before reading the buttons anyway. */
int btn_idle_wait_ms(const btn_idle_t *t, bool armed);

const char *btn_idle_state(const btn_idle_t *t);

#ifdef __cplusplus
}
#endif
