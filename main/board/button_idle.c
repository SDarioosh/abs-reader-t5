#include "button_idle.h"

/* A line that stays low this many arm attempts in a row (one per poll, so about 10 s) is
 * held by something: give up on it rather than log it forever. */
#define BTN_STUCK_AFTER 100

void btn_idle_note_int(btn_idle_t *t, bool button_down, int64_t now_ms)
{
    t->int_wakes++;
    if (button_down) {
        return;
    }
    if (now_ms - t->window_start_ms >= BTN_STORM_WINDOW_MS) {
        t->window_start_ms = now_ms;
        t->window_wakes = 0;
    }
    if (++t->window_wakes > BTN_STORM_MAX && !t->broken) {
        t->broken = true;
        t->why = BTN_BROKEN_STORM;
    }
}

void btn_idle_note_poll_found(btn_idle_t *t)
{
    if (btn_idle_trusted(t)) {
        t->broken = true;
        t->why = BTN_BROKEN_MISSED;
    }
}

void btn_idle_note_unarmed(btn_idle_t *t, int in_a_row)
{
    if (in_a_row >= BTN_STUCK_AFTER && !t->broken) {
        t->broken = true;
        t->why = BTN_BROKEN_STUCK;
    }
}

bool btn_idle_trusted(const btn_idle_t *t)
{
    return !t->broken && t->int_wakes >= BTN_INT_TRUST_AFTER;
}

int btn_idle_wait_ms(const btn_idle_t *t, bool armed)
{
    return armed && btn_idle_trusted(t) ? BUTTON_SAFETY_MS : BUTTON_POLL_MS;
}

const char *btn_idle_state(const btn_idle_t *t)
{
    if (t->broken) {
        static const char *const why[] = {"polling", "polling (INT missed a press)",
                                          "polling (interrupt storm)", "polling (INT held low)"};
        return why[t->why < 4 ? t->why : 0];
    }
    return btn_idle_trusted(t) ? "INT (trusted)" : "polling until INT proves itself";
}
