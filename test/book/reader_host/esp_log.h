/* Host stand-in (test_reader_ui.c): log lines are checked for their format and dropped. */
#pragma once

static inline __attribute__((format(printf, 2, 3))) void host_log(const char *tag, const char *fmt, ...)
{
    (void)tag;
    (void)fmt;
}

#define ESP_LOGE(tag, ...) host_log(tag, __VA_ARGS__)
#define ESP_LOGW(tag, ...) host_log(tag, __VA_ARGS__)
#define ESP_LOGI(tag, ...) host_log(tag, __VA_ARGS__)
#define ESP_LOGD(tag, ...) host_log(tag, __VA_ARGS__)
