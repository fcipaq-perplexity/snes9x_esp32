/* This file is part of Snes9x. See LICENSE file. */

/*
 * Performance counters (menuconfig "Snes9x" > SNES_PERF_STATS).
 *
 * Every counter is a 32 bit value that is written by one core only and never
 * reset: CPU cycles (esp_cpu_get_cycle_count(), per core) or event counts. The
 * report (main.cpp, once per second) prints the difference to the previous
 * snapshot, so no locking is needed and wrapping around is harmless (at 360 MHz
 * a cycle counter wraps after 11.9 s, the report runs every second).
 *
 * "core 0" / "core 1" as in the rest of the snes9x sources: core 0 runs the
 * emulation (CPU 1 of the ESP32-P4), core 1 is the helper core (CPU 0).
 */
#ifndef _PERF_STATS_H_
#define _PERF_STATS_H_

#include <stdint.h>
#include "port.h"

#if SNES_PERF_STATS

#include "esp_cpu.h"

typedef struct
{
   /* ---- core 0 (emulation, CPU 1) ---- */
   uint32_t frames;               /* S9xMainLoop calls */
   uint32_t mainloop_cycles;      /* in S9xMainLoop (emulation incl. rendering and APU waits) */
   uint32_t render_cycles;        /* in S9xUpdateScreen (incl. waiting for core 1's part) */
   uint32_t render_batches;       /* S9xUpdateScreen calls */
   uint32_t render_wait_cycles;   /* waiting for core 1 to finish its part of a batch */
   uint32_t apu_sync_cycles;      /* waiting in S9xAPUSync for the APU to catch up (all callers) */
   uint32_t apu_sync_calls;
   uint32_t apu_sync_waits;       /* calls that had to wait for the APU */
   uint32_t apu_sync_dma_cycles;  /* S9xAPUSync calls from S9xDoDMA (whole call) */
   uint32_t apu_sync_dma_calls;

   /* ---- core 1 (helper, CPU 0) ---- */
   uint32_t h_apu_cycles;         /* S9xAPUCore1Run calls that executed something */
   uint32_t h_apu_instr;          /* SPC700 instructions (or idle steps) */
   uint32_t h_render_cycles;      /* render jobs */
   uint32_t h_render_jobs;
   uint32_t h_mix_cycles;         /* audio mixing */
   uint32_t h_idle_cycles;        /* loop passes with nothing to do (incl. sleeping) */
   /* wall time minus the above = the helper task did not run (other tasks) or loop overhead */

   /* ---- LCD refresh interrupt (CPU 0), see lcd_drv.c ---- */
   /* (counted in lcd_isr_cycles / lcd_isr_count there, the lcd component has no snes9x headers) */
} snes_perf_t;

extern snes_perf_t S9xPerf;

#define PERF_CYCLES()          ((uint32_t) esp_cpu_get_cycle_count())
#define PERF_ADD(field, v)     (S9xPerf.field += (uint32_t) (v))
#define PERF_INC(field)        (S9xPerf.field++)
#define PERF_DECLARE_T0()      uint32_t perf_t0 = PERF_CYCLES()
#define PERF_SINCE_T0(field)   PERF_ADD(field, PERF_CYCLES() - perf_t0)

#else

#define PERF_CYCLES()          0u
#define PERF_ADD(field, v)     do {} while (0)
#define PERF_INC(field)        do {} while (0)
#define PERF_DECLARE_T0()      do {} while (0)
#define PERF_SINCE_T0(field)   do {} while (0)

#endif
#endif
