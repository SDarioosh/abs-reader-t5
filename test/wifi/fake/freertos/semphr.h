#pragma once
#include "freertos/FreeRTOS.h"
typedef struct fake_mutex *SemaphoreHandle_t;
SemaphoreHandle_t xSemaphoreCreateRecursiveMutex(void);
BaseType_t xSemaphoreTakeRecursive(SemaphoreHandle_t m, TickType_t t);
BaseType_t xSemaphoreGiveRecursive(SemaphoreHandle_t m);
