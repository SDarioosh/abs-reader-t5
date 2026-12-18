/* Light: the front light's brightness (a big number, a bar to tap, Dimmer/Brighter, quick
 * levels) and how long it stays on after the last touch. The T5 Pro's light is a single
 * white LED channel (one PWM pin, see board/rd_pins.h), so brightness is all it can vary;
 * the warm-light colour of the Lite model needs a second channel this board doesn't have. */
#include <stdio.h>

#include "gfx.h"
#include "rd_app.h"
#include "ui_layout.h"
#include "ui_screens.h"
#include "ui_widgets.h"

extern const ui_screen_t ui_light_screen;

enum { A_LEVEL = 1, A_STEP, A_IDLE };

#define NUM_BASE 230
#define BAR_Y 270
#define BAR_H 64
#define STEP_Y (BAR_Y + BAR_H + 24)
#define QUICK_LABEL_Y 520
#define QUICK_Y 540
#define IDLE_LABEL_Y 690
#define IDLE_Y 710
#define BTN_H 66
#define TOP_AREA ((EpdRect){0, TOP, W, IDLE_Y - TOP + BTN_H + 40})

static const struct {
    const char *name;
    int level;
} QUICK[] = {{"Off", 0}, {"Low", 10}, {"Mid", 35}, {"High", 65}, {"Full", 100}};

static const struct {
    const char *name;
    int minutes;
} IDLE[] = {{"1 min", 1}, {"3 min", 3}, {"10 min", 10}, {"Stay on", 0}};

static void light_draw(void)
{
    ui_header("Light", NULL);
    const int level = rd_app_light();
    char big[16];
    if (level > 0) {
        snprintf(big, sizeof(big), "%d%%", level);
    } else {
        snprintf(big, sizeof(big), "Off");
    }
    gfx_text(HUGE, (W - gfx_text_width(HUGE, big)) / 2, NUM_BASE, big, GFX_INK);
    gfx_text(TEXT, (W - gfx_text_width(TEXT, "Tap the bar, or use the buttons")) / 2, NUM_BASE + 44,
             "Tap the bar, or use the buttons", GFX_INK);
    ui_progress_bar((EpdRect){MARGIN, BAR_Y + 40, LIST_W, BAR_H}, level, 100);

    const int bw = (LIST_W - 16) / 2;
    ui_button((EpdRect){MARGIN, STEP_Y + 40, bw, BTN_H}, "\xe2\x80\x93  Dimmer", A_STEP, -5, false);
    ui_button((EpdRect){MARGIN + bw + 16, STEP_Y + 40, bw, BTN_H}, "+  Brighter", A_STEP, 5, false);

    gfx_text(TEXT_B, MARGIN, QUICK_LABEL_Y + 30, "Quick levels", GFX_INK);
    const int n = 5, gap = 8, qw = (LIST_W - (n - 1) * gap) / n;
    for (int i = 0; i < n; i++) {
        ui_button((EpdRect){MARGIN + i * (qw + gap), QUICK_Y + 20, qw, BTN_H}, QUICK[i].name, A_LEVEL,
                  QUICK[i].level, level == QUICK[i].level);
    }

    gfx_text(TEXT_B, MARGIN, IDLE_LABEL_Y + 30, "Turn the light off after no touch for", GFX_INK);
    const int idle = rd_app_light_idle_min();
    const int m = 4, iw = (LIST_W - (m - 1) * gap) / m;
    for (int i = 0; i < m; i++) {
        ui_button((EpdRect){MARGIN + i * (iw + gap), IDLE_Y + 20, iw, BTN_H}, IDLE[i].name, A_IDLE,
                  IDLE[i].minutes, idle == IDLE[i].minutes);
    }
    ui_paragraph(TEXT, IDLE_Y + 20 + BTN_H + 50, "The side button turns the light on and off from any screen.", 3);
}

static void set_level(int percent)
{
    percent = percent < 0 ? 0 : percent > 100 ? 100 : percent;
    rd_app_set_light(percent);
    ui_invalidate_area(TOP_AREA);
}

static void light_hit(int id, int arg, bool lng)
{
    (void)lng;
    switch (id) {
    case A_LEVEL: set_level(arg); break;
    case A_STEP: set_level(rd_app_light() + arg); break;
    case A_IDLE:
        rd_app_set_light_idle_min(arg);
        ui_invalidate_area(TOP_AREA);
        break;
    default: break;
    }
}

static bool light_gesture(gesture_kind_t k, int x, int y)
{
    /* the bar is not a hit region: its tap arrives here with the position */
    if (k == GESTURE_TAP && y >= BAR_Y + 20 && y < BAR_Y + 40 + BAR_H + 20) {
        int p = (x - MARGIN) * 100 / LIST_W;
        p = (p + 2) / 5 * 5; /* steps of 5 */
        set_level(p < 3 ? 0 : p);
        return true;
    }
    return false;
}

const ui_screen_t ui_light_screen = {
    .name = "light",
    .draw = light_draw,
    .on_hit = light_hit,
    .on_gesture = light_gesture,
};

void ui_light_open(void)
{
    if (ui_top() != &ui_light_screen) {
        ui_push(&ui_light_screen);
    }
}
