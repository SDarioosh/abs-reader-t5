#pragma once
#include <stdio.h>
extern int fake_log_verbose;
#define FAKE_LOG_(lvl, tag, fmt, ...)                                                   \
    do {                                                                                \
        if (fake_log_verbose) fprintf(stderr, "%s %s: " fmt "\n", lvl, tag, ##__VA_ARGS__); \
    } while (0)
#define ESP_LOGI(tag, fmt, ...) FAKE_LOG_("I", tag, fmt, ##__VA_ARGS__)
#define ESP_LOGW(tag, fmt, ...) FAKE_LOG_("W", tag, fmt, ##__VA_ARGS__)
#define ESP_LOGE(tag, fmt, ...) FAKE_LOG_("E", tag, fmt, ##__VA_ARGS__)
#define ESP_LOGD(tag, fmt, ...) FAKE_LOG_("D", tag, fmt, ##__VA_ARGS__)
