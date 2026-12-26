/* Host stand-in for ESP-IDF's heap_caps: PSRAM is the ordinary heap here. */
#pragma once
#include <stdlib.h>
#define MALLOC_CAP_SPIRAM (1 << 10)
#define MALLOC_CAP_8BIT (1 << 2)
#define MALLOC_CAP_INTERNAL (1 << 11)
#define heap_caps_calloc(n, size, caps) ((void)(caps), calloc((n), (size)))
#define heap_caps_malloc(size, caps) ((void)(caps), malloc(size))
