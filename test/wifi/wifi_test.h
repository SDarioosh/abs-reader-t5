/* A tiny runner for test/wifi: each test runs in a child process (rd_wifi.c keeps its state
 * in statics) with a fresh fake driver; WIFI_VERBOSE=1 prints the firmware's log. */
#pragma once
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "check.h"
#include "esp_log.h"
#include "fake_wifi.h"
#include "rd_wifi.h"

typedef void (*wifi_test_fn)(void);

static int wifi_run(const char *name, wifi_test_fn fn)
{
    fflush(stdout);
    fflush(stderr);
    const pid_t pid = fork();
    if (pid == 0) {
        check_failures = 0; /* the parent's count isn't this test's */
        fake_reset();
        const char *v = getenv("WIFI_VERBOSE");
        fake_log_verbose = v && v[0] == '1';
        fn();
        fflush(stderr);
        _exit(check_failures > 255 ? 255 : check_failures);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    const int fails = WIFEXITED(st) ? WEXITSTATUS(st) : 1;
    fprintf(stderr, "%s %s\n", fails ? "FAIL" : "ok  ", name);
    return fails ? 1 : 0;
}

/* rd_wifi_init + the saved networks, in this order (password "pw" + the name). */
static inline void wifi_setup(int n, const char *const *ssids)
{
    rd_wifi_init();
    rd_wifi_net_t nets[RD_WIFI_MAX];
    memset(nets, 0, sizeof(nets));
    for (int i = 0; i < n; i++) {
        snprintf(nets[i].ssid, sizeof(nets[i].ssid), "%s", ssids[i]);
        snprintf(nets[i].password, sizeof(nets[i].password), "pw%s", ssids[i]);
    }
    rd_wifi_set_networks(nets, n);
}
#define PW(ssid) ("pw" ssid)
