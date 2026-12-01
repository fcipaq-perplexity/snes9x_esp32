#pragma once
/* host stub of ESP-IDF's esp_cpu.h */
#include <stdint.h>
#include <time.h>
static inline uint32_t esp_cpu_get_cycle_count(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC, &ts);
   return (uint32_t) ((uint64_t) ts.tv_sec * 360000000u + (uint64_t) ts.tv_nsec * 36 / 100);  /* "360 MHz" */
}
