#pragma once
/* host stub of ESP-IDF's esp_heap_caps.h */
#include <stdlib.h>
#define MALLOC_CAP_INTERNAL (1 << 0)
#define MALLOC_CAP_SPIRAM   (1 << 1)
#define MALLOC_CAP_8BIT     (1 << 2)
#define MALLOC_CAP_DMA      (1 << 3)
static inline void* heap_caps_malloc(size_t n, unsigned caps) { (void) caps; return malloc(n); }
static inline void* heap_caps_calloc(size_t a, size_t b, unsigned caps) { (void) caps; return calloc(a, b); }
