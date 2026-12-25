/* USB console of the reader, modelled on Athena's PDA console. Commands post events to the
 * UI task (never draw from here: the UI task owns the framebuffer and the screen stack),
 * except fb, which only reads the framebuffer. The API key is never printed. */
#include "rd_console.h"

#include <dirent.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp_console.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"
#include "rd_app.h"
#include "rd_board.h"
#include "rd_epd.h"
#include "rd_font_cache.h"
#include "rd_net.h"
#include "rd_sd.h"
#include "rd_settings.h"
#include "rd_touch.h"
#include "rd_setup_form.h"
#include "rd_wifi.h"
#include "ui_screens.h"
#if CONFIG_RD_TARGET_QEMU
#include "rd_qemu.h"
#endif

static void post(const rd_ev_t *ev)
{
    if (!rd_app_post(ev)) {
        printf("event queue full\n");
    }
}

static int cmd_screen(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: screen <setup|library|downloaded|status|wifi|phone|reader|menu>\n");
        return 1;
    }
    char *name = strdup(argv[1]);
    if (!name) {
        return 1;
    }
    const rd_ev_t ev = {.type = RD_EV_SCREEN, .data = name};
    if (!rd_app_post(&ev)) {
        free(name);
        printf("event queue full\n");
    }
    return 0;
}

static int cmd_tap(int argc, char **argv)
{
    if (argc < 3) {
        printf("usage: tap <x> <y> [long]   (portrait screen pixels, 540 x 960)\n");
        return 1;
    }
    const bool lng = argc >= 4 && strcmp(argv[3], "long") == 0;
    const rd_ev_t ev = {.type = RD_EV_GESTURE, .gesture = lng ? GESTURE_LONG : GESTURE_TAP,
                        .x = atoi(argv[1]), .y = atoi(argv[2])};
    post(&ev);
    return 0;
}

static int cmd_swipe(int argc, char **argv)
{
    static const struct {
        const char *name;
        gesture_kind_t kind;
    } dirs[] = {{"left", GESTURE_SWIPE_LEFT},
                {"right", GESTURE_SWIPE_RIGHT},
                {"up", GESTURE_SWIPE_UP},
                {"down", GESTURE_SWIPE_DOWN}};
    for (size_t i = 0; argc >= 2 && i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        if (strcmp(argv[1], dirs[i].name) == 0) {
            const rd_ev_t ev = {.type = RD_EV_GESTURE, .gesture = dirs[i].kind, .x = RD_SCR_W / 2,
                                .y = RD_SCR_H / 2};
            post(&ev);
            return 0;
        }
    }
    printf("usage: swipe <left|right|up|down>\n");
    return 1;
}

static int cmd_button(int argc, char **argv)
{
    if (argc < 2 || (strcmp(argv[1], "boot") != 0 && strcmp(argv[1], "side") != 0)) {
        printf("usage: button <boot|side> [long]\n");
        return 1;
    }
    const t5_button_t b = strcmp(argv[1], "boot") == 0 ? T5_BUTTON_BOOT : T5_BUTTON_SIDE;
    const bool lng = argc >= 3 && strcmp(argv[2], "long") == 0;
    const rd_ev_t ev = {.type = RD_EV_BUTTON, .arg = ((int)b << 1) | lng};
    post(&ev);
    return 0;
}

static int cmd_redraw(int argc, char **argv)
{
    const rd_ev_t ev = {.type = RD_EV_REDRAW, .arg = argc >= 2 && strcmp(argv[1], "clean") == 0};
    post(&ev);
    return 0;
}

/* The framebuffer as base64 between markers (the physical landscape buffer, 4 bits per
 * pixel, and the rotation to view it upright): the same format as Athena's tools/fbdump.py. */
static int cmd_fb(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    const uint8_t *fb = rd_epd_fb();
    const size_t total = RD_EPD_W / 2 * RD_EPD_H;
    printf("FB BEGIN %d %d %08" PRIx32 " %d\n", RD_EPD_W, RD_EPD_H, esp_rom_crc32_le(0, fb, total),
           rd_epd_rotation());
    unsigned char line[160];
    for (size_t off = 0; off < total; off += 96) {
        const size_t n = total - off < 96 ? total - off : 96;
        size_t olen = 0;
        mbedtls_base64_encode(line, sizeof(line), &olen, fb + off, n);
        line[olen] = 0;
        printf("%s\n", line);
    }
    printf("FB END\n");
    return 0;
}

static int cmd_wifi(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "on") == 0) {
        printf("connecting...\n");
        const bool ok = rd_wifi_acquire(20000);
        if (ok) {
            rd_wifi_release(); /* stays up for the idle time, then goes off */
        } else {
            printf("failed: %s\n", rd_wifi_last_error());
        }
    } else if (argc >= 2 && strcmp(argv[1], "off") == 0) {
        if (rd_net_busy()) {
            printf("a network job is running; try again when it is done\n");
            return 1;
        }
        rd_wifi_stop();
    }
    char d[160];
    rd_wifi_describe(d, sizeof(d));
    printf("wifi: %s%s\n", d, rd_wifi_time_synced() ? " (SNTP time set)" : "");
    return 0;
}

static int cmd_sync(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    if (!rd_app()->signed_in) {
        printf("not signed in\n");
        return 1;
    }
    rd_job_t j = {.kind = RD_JOB_SYNC_ALL};
    if (ui_reader_is_open()) {
        /* the open book's record is in RAM: sync that one (rd_sync_all would miss it) */
        j.kind = RD_JOB_SYNC_BOOK;
        rd_settings_get_str("last_book", j.id, sizeof(j.id));
    }
    printf("%s queued\n", rd_net_submit(&j) ? rd_job_name(j.kind) : "nothing");
    char last[120];
    rd_net_last_sync(last, sizeof(last));
    printf("last sync: %s\n", last[0] ? last : "none yet");
    return 0;
}

static bool under_card(const char *path)
{
    return strncmp(path, RD_SD_MOUNT "/", strlen(RD_SD_MOUNT) + 1) == 0 && !strstr(path, "..");
}

static int cmd_ls(int argc, char **argv)
{
    const char *path = argc >= 2 ? argv[1] : RD_SD_BOOKS_DIR;
    DIR *d = opendir(path);
    if (!d) {
        printf("can't open %s\n", path);
        return 1;
    }
    struct dirent *e;
    char full[300];
    int n = 0;
    while ((e = readdir(d)) != NULL) {
        snprintf(full, sizeof(full), "%s/%s", path, e->d_name);
        struct stat st;
        if (stat(full, &st) == 0 && S_ISDIR(st.st_mode)) {
            printf("  %s/\n", e->d_name);
        } else {
            printf("  %-40s %ld\n", e->d_name, (long)(stat(full, &st) == 0 ? st.st_size : -1));
        }
        n++;
    }
    closedir(d);
    printf("%d entries\n", n);
    return 0;
}

static int cmd_rm(int argc, char **argv)
{
    if (argc < 2 || !under_card(argv[1])) {
        printf("usage: rm <path under " RD_SD_MOUNT "/> (folders are removed with everything in them)\n");
        return 1;
    }
    if (rd_net_busy()) {
        printf("a network job is running; try again when it is done\n");
        return 1;
    }
    rd_app_files_lock();
    const int rc = rd_fs_is_dir(argv[1]) ? rd_fs_rmtree(argv[1]) : unlink(argv[1]);
    rd_app_files_unlock();
    printf("%s\n", rc == 0 ? "removed" : "failed");
    return rc == 0 ? 0 : 1;
}

static int cmd_mv(int argc, char **argv)
{
    if (argc < 3 || !under_card(argv[1]) || !under_card(argv[2])) {
        printf("usage: mv <from> <to> (both under " RD_SD_MOUNT "/; <to> must not exist)\n");
        return 1;
    }
    rd_app_files_lock();
    const int rc = rename(argv[1], argv[2]);
    rd_app_files_unlock();
    printf("%s\n", rc == 0 ? "moved" : "failed");
    return rc == 0 ? 0 : 1;
}

static int cmd_sd(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    char d[160];
    rd_sd_describe(d, sizeof(d));
    printf("sd: %s\n", d);
    return 0;
}

static int cmd_settings(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    const rd_app_state_t *a = rd_app();
    char s[ABS_URL_LEN], u[64], id[ABS_ID_LEN];
    printf("config: %s%s%s\n", a->cfg_state == RD_CFG_OK ? "ok" : "not usable", a->cfg_err[0] ? ": " : "",
           a->cfg_err);
    printf("server: %s\n", a->server[0] ? a->server : "-");
    printf("user: %s (%s)\n", a->username[0] ? a->username : "-",
           a->signed_in ? "signed in" : "not signed in");
    printf("key: %s\n", rd_app_has_key() ? "stored" : "none");
    if (rd_settings_load_account(s, sizeof(s), u, sizeof(u), id, sizeof(id))) {
        printf("key accepted by: %s as %s\n", s, u);
    }
    rd_settings_get_str("last_book", id, sizeof(id));
    printf("last book: %s\n", id[0] ? id : "-");
    const rd_prefs_t *p = &a->prefs;
    printf("prefs: clean every %d, sleep %d min, fast turns %s, sort %d, light %d%% (on: %d%%)\n",
           p->clean_every, p->sleep_min, p->fast_turns ? "on" : "off", p->sort, p->light, p->light_on);
    const rd_layout_settings_t *l = &a->layout;
    printf("text: %s, size %d, spacing %d%%, margin %d, %s, %s\n", l->family ? "sans" : "serif",
           l->size, l->line_spacing, l->margin, l->justify ? "justified" : "ragged",
           l->para_spacing ? "paragraph space" : "indent");
    rd_epd_stats_t st;
    rd_epd_get_stats(&st);
    printf("epd: rotation %d, %d updates since clean, clean every %d\n", rd_epd_rotation(),
           st.since_clean, rd_epd_clean_every());
    return 0;
}

static int cmd_batt(int argc, char **argv)
{
#if CONFIG_RD_TARGET_QEMU
    if (argc >= 2) {
        rd_qemu_set_battery(atoi(argv[1]), argc >= 3 && strcmp(argv[2], "charging") == 0);
    }
#else
    (void)argc;
    (void)argv;
#endif
    t5_battery_t b;
    const esp_err_t err = t5_battery_read(&b);
    printf("battery: %s, %d mV, %d%%, %s, USB %s%s\n", b.present ? "present" : "absent", b.millivolts,
           b.percent, b.charging ? "charging" : "not charging", b.vbus ? "in" : "out",
           err == ESP_OK ? "" : " (read error)");
    return 0;
}

#if CONFIG_RD_TARGET_QEMU
static int cmd_bootfault(int argc, char **argv)
{
    const char *m = argc >= 2 ? argv[1] : "";
    const int v = strcmp(m, "board") == 0 ? RD_QEMU_FAULT_BOARD : strcmp(m, "crash") == 0 ? RD_QEMU_FAULT_CRASH : 0;
    if (v == 0 && strcmp(m, "off") != 0) {
        printf("usage: bootfault board|crash|off\n");
        return 1;
    }
    rd_settings_set_int("qfault", v);
    printf("bootfault %s (from the next start-up)\n", m);
    return 0;
}
#endif

static int cmd_light(int argc, char **argv)
{
    if (argc >= 2) {
        rd_app_set_light(atoi(argv[1]));
    }
    printf("front light %d%%\n", rd_app_light());
    return 0;
}

static int cmd_sleep(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    const rd_ev_t ev = {.type = RD_EV_SLEEP};
    post(&ev);
    return 0;
}

static int cmd_heap(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    printf("heap: internal free %u min %u largest %u, psram free %u min %u largest %u\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    static const char *const tasks[] = {"ui", "net", "touch", "buttons"};
    printf("stack left:");
    for (size_t i = 0; i < sizeof(tasks) / sizeof(tasks[0]); i++) {
        TaskHandle_t t = xTaskGetHandle(tasks[i]);
        if (t) {
            printf(" %s %u", tasks[i], (unsigned)uxTaskGetStackHighWaterMark(t));
        }
    }
    printf(" bytes\n");
    return 0;
}

/* What keeps the reader awake (docs/BATTERY-BENCH.md "What to measure on the T5"). */
static int cmd_power(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    t5_board_print_power();
    rd_touch_print();
    printf("ui tick: every %d ms\n", ui_tick_period_ms());
    rd_epd_stats_t st;
    rd_epd_get_stats(&st);
    printf("epd: last partial %d ms, full %d ms, clean %d ms (%lu/%lu/%lu updates, %lu skipped)\n",
           st.last_ms[RD_EPD_PARTIAL], st.last_ms[RD_EPD_FULL], st.last_ms[RD_EPD_CLEAN],
           (unsigned long)st.count[RD_EPD_PARTIAL], (unsigned long)st.count[RD_EPD_FULL],
           (unsigned long)st.count[RD_EPD_CLEAN], (unsigned long)st.skipped);
    rd_font_cache_stats_t fc;
    rd_font_cache_stats(&fc);
    printf("draw: last screen %d ms; glyphs unpacked once: %d fonts, %ld glyphs, %u KB, %ld fell back, %ld freed\n",
           ui_last_draw_ms(), fc.fonts, fc.glyphs, (unsigned)(fc.bytes / 1024), fc.fallbacks, fc.evictions);
    return 0;
}

static int cmd_reboot(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    esp_restart();
    return 0;
}

/* The reader's sign-in: an Audiobookshelf API key (ABS 2.26+, made by an admin under Settings >
 * API Keys, with no expiry). It goes into NVS only, never onto the card, and is never printed.
 * The reader restarts so every part of the app starts from the stored key. */
static int cmd_apikey(int argc, char **argv)
{
    if (argc == 1) {
        char srv[ABS_URL_LEN] = "";
        rd_settings_load_login(srv, sizeof(srv));
        printf("key: %s%s%s\n", rd_app_has_key() ? "stored" : "none", srv[0] ? " for " : "", srv);
        printf("usage: apikey <server-url> <key> | apikey <key> | apikey clear\n");
        return 0;
    }
    if (rd_net_busy()) {
        printf("a network job is running; try again when it is done\n");
        return 1;
    }
    if (argc == 2 && strcmp(argv[1], "clear") == 0) {
        rd_settings_forget_key();
        printf("key erased; restarting\n");
        fflush(stdout);
        vTaskDelay(pdMS_TO_TICKS(300));
        esp_restart();
        return 0;
    }
    if (argc > 3) {
        printf("usage: apikey <server-url> <key> | apikey <key> | apikey clear\n");
        return 1;
    }
    const char *key = argv[argc - 1];
    char srv[ABS_URL_LEN] = "";
    if (argc == 3) {
        abs_normalize_url(argv[1], srv, sizeof(srv));
    } else {
        snprintf(srv, sizeof(srv), "%s", rd_app()->server); /* the server config.json names */
    }
    if (strlen(srv) < 9) { /* "https://" and a host */
        printf("no server known: use apikey <server-url> <key>\n");
        return 1;
    }
    const char *problem = rd_apikey_problem(key, ABS_TOKEN_LEN); /* the phone setup page's check too */
    if (problem) {
        printf("%s (%u characters)\n", problem, (unsigned)strlen(key));
        return 1;
    }
    rd_settings_save_key(srv, key);
    printf("key saved for %s; restarting\n", srv);
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(300));
    esp_restart();
    return 0;
}

static void reg(const char *name, const char *help, esp_console_cmd_func_t fn)
{
    const esp_console_cmd_t c = {.command = name, .help = help, .func = fn};
    ESP_ERROR_CHECK(esp_console_cmd_register(&c));
}

void rd_console_start(void)
{
    static bool started;
    if (__atomic_exchange_n(&started, true, __ATOMIC_SEQ_CST)) {
        return; /* config.json read again (setup screen, sign-in): already running */
    }
    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t cfg = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    cfg.prompt = "abs> ";
    cfg.task_stack_size = 6144; /* 4096 overflowed (apikey, then fb); 8192 has no free block once signed in */
    cfg.max_cmdline_length = 1100; /* "apikey <server> <key>": a key is a few hundred characters */
#if CONFIG_ESP_CONSOLE_UART
    /* UART0: the emulator build (sdkconfig.qemu), where QEMU's serial port is the console */
    esp_console_dev_uart_config_t dev = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
    if (esp_console_new_repl_uart(&dev, &cfg, &repl) != ESP_OK) {
        ESP_LOGE("console", "no UART console");
        return;
    }
#else
    esp_console_dev_usb_serial_jtag_config_t dev = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    if (esp_console_new_repl_usb_serial_jtag(&dev, &cfg, &repl) != ESP_OK) {
        ESP_LOGE("console", "no USB console");
        return;
    }
#endif
    esp_console_register_help_command();
    reg("screen", "screen <setup|library|downloaded|status|wifi|phone|reader|menu>: show a screen", cmd_screen);
    reg("tap", "tap <x> <y> [long]: a touch at portrait pixels", cmd_tap);
    reg("swipe", "swipe <left|right|up|down>", cmd_swipe);
    reg("button", "button <boot|side> [long]: as if pressed", cmd_button);
    reg("redraw", "redraw [clean]: draw the screen again", cmd_redraw);
    reg("fb", "Dump the framebuffer as base64 (FB BEGIN ... FB END)", cmd_fb);
    reg("wifi", "wifi [on|off]: state, connect for a while, or stop", cmd_wifi);
    reg("sync", "Sync positions now (the open book, or every downloaded book)", cmd_sync);
    reg("ls", "ls [path]: list a folder (default: the books folder)", cmd_ls);
    reg("rm", "rm <path>: delete a file or folder on the card", cmd_rm);
    reg("mv", "mv <from> <to>: rename a file on the card", cmd_mv);
    reg("sd", "SD card state and free space", cmd_sd);
    reg("settings", "Config, account (no secrets), preferences and text settings", cmd_settings);
    reg("batt", "Battery gauge (emulator: batt <percent> [charging] sets it)", cmd_batt);
#if CONFIG_RD_TARGET_QEMU
    reg("bootfault", "Emulator: board|crash|off, a start-up fault from the next boot", cmd_bootfault);
#endif
    reg("light", "light [0-100]: front light level", cmd_light);
    reg("sleep", "Deep sleep now (BOOT wakes)", cmd_sleep);
    reg("heap", "Free heap (internal, PSRAM) and the tasks' stack high-water marks", cmd_heap);
    reg("power", "Clock, light sleep and what holds it off (PM locks), buttons, touch", cmd_power);
    reg("reboot", "Restart", cmd_reboot);
    reg("apikey", "apikey <server-url> <key> | <key> | clear: set the sign-in key (saved in NVS, never printed)",
        cmd_apikey);
    ESP_ERROR_CHECK(esp_console_start_repl(repl));
}
