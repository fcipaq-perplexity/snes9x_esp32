/* This file is part of Snes9x. See LICENSE file. */

#ifndef _PORT_H_
#define _PORT_H_

#include <limits.h>
#include <stdbool.h>
#include <string.h>
#include <sys/types.h>

#include "esp_attr.h"   /* IRAM_ATTR */
#include "sdkconfig.h"

/* Dual core features (menuconfig "Snes9x"), named as in the RP2350 build:
 *  APU_ON_CORE1:    SPC700 + audio mixing on the helper core (apu_core1.h)
 *  RENDER_ON_CORE1: every batch of lines is rendered on both cores (render_core1.h)
 * "core 1" is the helper core: CPU 0 on the ESP32-P4, the emulation runs on CPU 1. */
#ifndef APU_ON_CORE1
#ifdef CONFIG_SNES_APU_ON_CORE1
#define APU_ON_CORE1 1
#else
#define APU_ON_CORE1 0
#endif
#endif
/* performance counters, see perf_stats.h */
#ifndef SNES_PERF_STATS
#ifdef CONFIG_SNES_PERF_STATS
#define SNES_PERF_STATS 1
#else
#define SNES_PERF_STATS 0
#endif
#endif
#ifndef RENDER_ON_CORE1
#ifdef CONFIG_SNES_RENDER_ON_CORE1
#define RENDER_ON_CORE1 1
#else
#define RENDER_ON_CORE1 0
#endif
#endif

#ifndef INLINE
#define INLINE inline
#endif

#ifdef PSP
#define PIXEL_FORMAT BGR555
#else
#define PIXEL_FORMAT RGB565
#endif
/* The above is used to disable the 16-bit graphics mode checks sprinkled
 * throughout the code, if the pixel format is always 16-bit. */

#include "pixform.h"

#ifndef _WIN32

#ifndef PATH_MAX
#define PATH_MAX 1024
#endif

#ifndef _MAX_DIR
#define _MAX_DIR   PATH_MAX
#endif

#ifndef _MAX_DRIVE
#define _MAX_DRIVE 1
#endif

#ifndef _MAX_FNAME
#define _MAX_FNAME PATH_MAX
#endif

#ifndef _MAX_EXT
#define _MAX_EXT   PATH_MAX
#endif

#ifndef _MAX_PATH
#define _MAX_PATH  PATH_MAX
#endif
#else /* _WIN32 */
#define strcasecmp  stricmp
#define strncasecmp strnicmp
#endif

#define SLASH_STR "/"
#define SLASH_CHAR '/'

#if defined(__i386__)  || defined(__i486__) || defined(__i586__) || defined(_XBOX1) || defined(__alpha__)
#define FAST_LSB_WORD_ACCESS
#elif defined(__MIPSEL__)
/* On little-endian MIPS, a 16-bit word can be read directly from an address
 * only if it's aligned. */
#define FAST_ALIGNED_LSB_WORD_ACCESS
#endif

#define ABS(X)   ((X) <  0  ? -(X) : (X))
#define MIN(A,B) ((A) < (B) ?  (A) : (B))
#define MAX(A,B) ((A) > (B) ?  (A) : (B))

/* Integer square root by Halleck's method, with Legalize's speedup */
static INLINE int32_t _isqrt(int32_t val)
{
   int32_t squaredbit, remainder, root;

   if (val < 1)
      return 0;

   squaredbit  = 1 << 30;
   remainder = val;
   root = 0;

   while (squaredbit > 0)
   {
      if (remainder >= (squaredbit | root))
      {
         remainder -= (squaredbit | root);
         root >>= 1;
         root |= squaredbit;
      }
      else
         root >>= 1;
      squaredbit >>= 2;
   }

   return root;
}
#endif
