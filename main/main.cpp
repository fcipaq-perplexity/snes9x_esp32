/*
 * Snes9x running on the ESP32-P4-Function-EV-Board
 *
 * Copyright (C) 2023 Daniel Kammer (daniel.kammer@web.de)
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 *
 */

/* ============================== INCLUDES ===================================*/
// debug
#include <errno.h>

// basics
#include <inttypes.h>
#include <cassert>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

// FreeRTOS
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

// platform
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"

// HW support
#include "i2s_audio.h"
#include "usbhid.h"

#include "emumgr.h"
#include "emumgr_hal.h"

extern "C" {
#include "lcd_drv.h"
}

#include "timing.h"

#include "hwcfg.h"
#include "picoengine.h"

// SNES
extern "C" {
#include "snes9x/snes9x.h"
#include "snes9x/soundux.h"
#include "snes9x/memmap.h"
#include "snes9x/apu.h"
#include "snes9x/display.h"
#include "snes9x/cpuexec.h"
#include "snes9x/srtc.h"
#include "snes9x/save.h"
#include "snes9x/gfx.h"
#include "snes9x/apu_core1.h"
#include "snes9x/render_core1.h"
#include "snes9x/perf_stats.h"
}

//#include <fonts/fontfiles/f13x16.h>
#include <fonts/fontfiles/picoheld_pixel_14_numbers.h>
#include <fonts/fontfiles/picoheld_pixel_5x7_rosa.h>

#define OSD_FONT picoheld_pixel_14_numbers

/* ============================== EMU COMPILE TIME SWITCHES ===================================*/
// video
#define PREFER_VSYNC_OVER_FPS (0) 
#define ENABLE_FRAMEDROPPING
#define TARGET_FPS (52)
#define TARGET_FRAME_DURATION (1000000 / TARGET_FPS)  // add a little margin

// sound
#define AUDIO_SAMPLE_RATE (22040 * TARGET_FPS / 60) // keep same sampling rate constant at lower fps //32040
#define AUDIO_BUFFER_NUM_FRAMES (5)
#define AUDIO_BUFFER_LENGTH (AUDIO_SAMPLE_RATE / TARGET_FPS)
#define AUDIO_MIX_CHUNK (32)  // stereo sample values mixed per step, so the helper core keeps running the SPC700 (and picks up render jobs) in between

// display: the frame buffer is 240 x 240 (SNES_VIS_* / SNES_FB_HEIGHT in snes9x/gfx.h).
// The 720 x 720 LCD shows 240 x 240 pixels at 3x, i.e. only SNES columns 8..247,
// so the renderer only draws those.
#define FB_WIDTH  (SNES_VIS_WIDTH)
#define FB_HEIGHT (SNES_FB_HEIGHT)

/* ============================== GLOBAL VARIABLES ===================================*/

static char *TAG = "SNES9x_ESP32-P4";

uint16_t *framebuffer[2];

typedef struct {
  // sound
  int16_t* audio_buf[2];
  volatile uint32_t frames_done;  // emulated frames; the helper mixes the audio of the latest one
  i2s_audio *audio_output;

  // snes9x
  uint8_t* SubScreen;

  // helper task on CPU 0 (SPC700, audio mixing, half of the rendering)
  TaskHandle_t helper_task;

} emulator_control_t;

emulator_control_t emulator_control;
extern emulator_state_t emulator_state;

// snes stuff
bool overclock_cycles = false;
int one_c = 4, slow_one_c = 5, two_c = 6;
extern SGFX GFX;       // snes9x API

/* ------------------------------ SNES callbacks -----------------------------------*/
static bool reset_handler(bool hard) {
  S9xReset();
  return true;
}

bool S9xInitDisplay(void) {
  // The frame buffer is 240 x 240 (see SNES_VIS_* in gfx.h); the core points
  // GFX.Screen etc. into it, 8 pixels left of each row
  GFX.Pitch = FB_WIDTH * 2;  // 16 bbp
  GFX.ZPitch = FB_WIDTH;

  // Separate sub screen buffer, only used with the "Subscreen memory" setting (S9xSubScreenMode).
  // By default the sub screen shares the frame buffer: seems crazy but works for Super Mario World et. al.
  emulator_control.SubScreen = (uint8_t*) heap_caps_malloc(FB_WIDTH * FB_HEIGHT * 2, MALLOC_CAP_SPIRAM); // 112 KB
  // z buffer in internal RAM (56 KB); the sub z buffer is allocated at the end of setup()
  S9xZBufferMem = (uint8_t *) heap_caps_malloc(FB_WIDTH * SNES_HEIGHT_EXTENDED, MALLOC_CAP_INTERNAL);
  return emulator_control.SubScreen && S9xZBufferMem;
}

// The sub z buffer (56 KB) goes to internal RAM if enough is left once everything else
// is set up (it is accessed for every pixel with colour math), else to PSRAM as before.
#define SUB_ZBUFFER_INTERNAL_RESERVE (64 * 1024)  // left for the emulation task, USB, SD card, ...
static bool alloc_sub_zbuffer() {
  const size_t size = FB_WIDTH * SNES_HEIGHT_EXTENDED;
  if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL) >= size + SUB_ZBUFFER_INTERNAL_RESERVE)
    S9xSubZBufferMem = (uint8_t *) heap_caps_malloc(size, MALLOC_CAP_INTERNAL);
  if (!S9xSubZBufferMem)
    S9xSubZBufferMem = (uint8_t *) heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
  if (!S9xSubZBufferMem)
    return false;

  ESP_LOGI(TAG, "sub z buffer in %s, %d bytes of internal RAM left",
           esp_ptr_internal(S9xSubZBufferMem) ? "internal RAM" : "PSRAM",
           (int) heap_caps_get_free_size(MALLOC_CAP_INTERNAL));

  S9xSetFrameBuffers((uint8_t *) framebuffer[0], NULL);
  return GFX.Screen && GFX.ZBuffer && GFX.SubZBuffer;
}

void S9xDeinitDisplay(void) {
}

uint32_t S9xReadJoypad(int32_t port) {
  if (port > 1)
    return 0;

  uint32_t joypad = 0;

  if (port == 0) {
    if (em_ctrl_is_pressed(BUTTON_LEFT)) joypad |= SNES_LEFT_MASK;
    if (em_ctrl_is_pressed(BUTTON_RIGHT)) joypad |= SNES_RIGHT_MASK;
    if (em_ctrl_is_pressed(BUTTON_UP))   joypad |= SNES_UP_MASK;
    if (em_ctrl_is_pressed(BUTTON_DOWN)) joypad |= SNES_DOWN_MASK;

    if (em_ctrl_is_pressed(BUTTON_ST))   joypad |= SNES_START_MASK;
    if (em_ctrl_is_pressed(BUTTON_SEL))  joypad |= SNES_SELECT_MASK;

    if (em_ctrl_is_pressed(BUTTON_L))    joypad |= SNES_TL_MASK;
    if (em_ctrl_is_pressed(BUTTON_R))    joypad |= SNES_TR_MASK;

    if (em_ctrl_is_pressed(BUTTON_A))    joypad |= SNES_A_MASK;
    if (em_ctrl_is_pressed(BUTTON_B))    joypad |= SNES_B_MASK;
    if (em_ctrl_is_pressed(BUTTON_X))    joypad |= SNES_X_MASK;
    if (em_ctrl_is_pressed(BUTTON_Y))    joypad |= SNES_Y_MASK;
  } else if (port == 1) {
    if (em_usb_ctrl_is_pressed(BUTTON_LEFT)) joypad |= SNES_LEFT_MASK;
    if (em_usb_ctrl_is_pressed(BUTTON_RIGHT)) joypad |= SNES_RIGHT_MASK;
    if (em_usb_ctrl_is_pressed(BUTTON_UP))   joypad |= SNES_UP_MASK;
    if (em_usb_ctrl_is_pressed(BUTTON_DOWN)) joypad |= SNES_DOWN_MASK;

    if (em_usb_ctrl_is_pressed(BUTTON_ST))   joypad |= SNES_START_MASK;
    if (em_usb_ctrl_is_pressed(BUTTON_SEL))  joypad |= SNES_SELECT_MASK;

    if (em_usb_ctrl_is_pressed(BUTTON_L))    joypad |= SNES_TL_MASK;
    if (em_usb_ctrl_is_pressed(BUTTON_R))    joypad |= SNES_TR_MASK;

    if (em_usb_ctrl_is_pressed(BUTTON_A))    joypad |= SNES_A_MASK;
    if (em_usb_ctrl_is_pressed(BUTTON_B))    joypad |= SNES_B_MASK;
    if (em_usb_ctrl_is_pressed(BUTTON_X))    joypad |= SNES_X_MASK;
    if (em_usb_ctrl_is_pressed(BUTTON_Y))    joypad |= SNES_Y_MASK;
  }

  return joypad;
}

bool S9xReadMousePosition(int32_t which1, int32_t *x, int32_t *y, uint32_t *buttons) {
  return false;
}

bool S9xReadSuperScopePosition(int32_t *x, int32_t *y, uint32_t *buttons) {
  return false;
}

bool JustifierOffscreen(void) {
  return true;
}

void JustifierButtons(uint32_t *justifiers) {
  (void)justifiers;
}

static void update_keymap(int id) {
}

static bool screenshot_handler(const char *filename, int width, int height) {
  //return rg_display_save_frame(filename, currentUpdate, width, height);
  return true;
}

void emu_panic(char* str)
{
  for (int i = 0; i < 10; i++) {
    printf(str);
    //sleep_ms(1000);
  }
  pwr_shutdown();

}

/* ------------------------- dual core hooks (snes9x/apu_core1.h, snes9x/render_core1.h) ------------------------------*/
// called by S9xAPUSync when the helper core does not catch up for a long time
extern "C" void S9xAPUCore1Stalled(void) {
  static uint32_t last_report = 0;
  if (millis() - last_report > 1000) {
    ESP_LOGE(TAG, "helper core (SPC700 / audio) stopped responding");
    last_report = millis();
  }
}

// the helper core while the APU is paused (menu): let the other tasks on CPU 0 run
extern "C" void S9xAPUCore1PauseIdle(void) {
  vTaskDelay(1);
}

#if RENDER_ON_CORE1 && !APU_ON_CORE1
// a render job was posted: wake the helper task (it sleeps between jobs when it does not run the APU)
extern "C" IRAM_ATTR void S9xRenderCore1Kick(void) {
  if (emulator_control.helper_task)
    xTaskNotifyGive(emulator_control.helper_task);
}
#endif

/* ------------------------- PERFORMANCE REPORT ------------------------------*/
#if SNES_PERF_STATS
// counted in lcd_drv.c (refresh interrupt, CPU 0)
extern "C" volatile uint32_t lcd_isr_cycles;
extern "C" volatile uint32_t lcd_isr_count;

static uint32_t perf_vsync_wait_cycles;  // CPU 1: waiting for vsync before the page flip

typedef struct {
  snes_perf_t p;
  uint32_t lcd_cycles, lcd_count, vsync;
  int64_t t_us;
#if RENDER_ON_CORE1
  render_split_stats_t split;
#endif
} perf_snapshot_t;

static void perf_take(perf_snapshot_t* s) {
  memcpy(&s->p, (const void*) &S9xPerf, sizeof(S9xPerf));
  s->lcd_cycles = lcd_isr_cycles;
  s->lcd_count = lcd_isr_count;
  s->vsync = perf_vsync_wait_cycles;
  s->t_us = esp_timer_get_time();
#if RENDER_ON_CORE1
  memcpy(&s->split, (const void*) &S9xRenderSplitStats, sizeof(S9xRenderSplitStats));
#endif
}

static perf_snapshot_t perf_last;

// start a new measuring period (after the menu, so the menu time is not counted)
static void perf_reset() {
  perf_take(&perf_last);
}

// "perf:" lines: share of each core's time per activity since the last report
static void perf_report(int fps) {
  perf_snapshot_t now;
  perf_take(&now);
  const snes_perf_t& a = perf_last.p;
  const snes_perf_t& b = now.p;
  double wall = (double) (now.t_us - perf_last.t_us) * CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;  // cycles
  if (wall <= 0)
    return;
#define D(f) ((uint32_t) (b.f - a.f))
#define PCT(c) (100.0 * (double) (c) / wall)
  uint32_t mainloop = D(mainloop_cycles), render = D(render_cycles), apuwait = D(apu_sync_cycles);
  double emu = (double) mainloop - render - apuwait;   // 65816, PPU registers, DMA, ... (APU waits inside rendering are not possible)
  if (emu < 0)
    emu = 0;
  uint32_t vsync = now.vsync - perf_last.vsync;
  double rest = wall - mainloop - vsync;                // OSD, page flip, frame limiter, input, ...
  ESP_LOGI(TAG, "perf CPU1 (emu): fps %d frames %u | emu %.1f%% render %.1f%% (waiting for CPU0 part %.1f%%, %u batches) "
                "apu-wait %.1f%% (%u syncs, %u waited; dma %u syncs %.1f%%) vsync-wait %.1f%% rest %.1f%%",
           fps, (unsigned) D(frames), PCT(emu), PCT(render), PCT(D(render_wait_cycles)), (unsigned) D(render_batches),
           PCT(apuwait), (unsigned) D(apu_sync_calls), (unsigned) D(apu_sync_waits), (unsigned) D(apu_sync_dma_calls),
           PCT(D(apu_sync_dma_cycles)), PCT(vsync), PCT(rest));

  uint32_t h_apu = D(h_apu_cycles), h_render = D(h_render_cycles), h_mix = D(h_mix_cycles), h_idle = D(h_idle_cycles);
  uint32_t lcd = now.lcd_cycles - perf_last.lcd_cycles;
  double other = wall - h_apu - h_render - h_mix - h_idle;
  ESP_LOGI(TAG, "perf CPU0 (helper): spc700 %.1f%% (%u steps) render %.1f%% (%u jobs) mix %.1f%% idle %.1f%% "
                "not running/other %.1f%% | lcd-isr %.1f%% (%u irqs, included above)",
           PCT(h_apu), (unsigned) D(h_apu_instr), PCT(h_render), (unsigned) D(h_render_jobs), PCT(h_mix), PCT(h_idle),
           PCT(other), PCT(lcd), (unsigned) (now.lcd_count - perf_last.lcd_count));
#if RENDER_ON_CORE1
  ESP_LOGI(TAG, "perf split: batches %u single %u taken_back %u share %u/256 min_us %u",
           (unsigned) (now.split.batches - perf_last.split.batches), (unsigned) (now.split.single - perf_last.split.single),
           (unsigned) (now.split.taken_back - perf_last.split.taken_back), (unsigned) now.split.share, (unsigned) now.split.min_us);
#endif
  ESP_LOGI(TAG, "perf heap: internal free %u (min %u, largest block %u), psram free %u",
           (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned) heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
           (unsigned) heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL), (unsigned) heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
#undef D
#undef PCT
  perf_last = now;
}
#else
static void perf_reset() {}
static void perf_report(int fps) { (void) fps; }
#endif

/* ------------------------- SETUP ------------------------------*/
void snes_init() {
  Settings.CyclesPercentage = 100;
  Settings.H_Max = SNES_CYCLES_PER_SCANLINE;
  Settings.FrameTimePAL = 20000;
  Settings.FrameTimeNTSC = 16667;
  Settings.ControllerOption = SNES_JOYPAD;
  Settings.HBlankStart = (256 * Settings.H_Max) / SNES_HCOUNTER_MAX;
  Settings.SoundPlaybackRate = AUDIO_SAMPLE_RATE;
  Settings.DisableSoundEcho = false;
  Settings.InterpolatedSound = true;
  Settings.ForcePAL = true;  
#ifdef USE_BLARGG_APU
  Settings.SoundInputRate = AUDIO_SAMPLE_RATE;
#endif

  if (!S9xInitMemory())
    emu_panic("Memory init failed!");

  if (!S9xInitAPU())
    emu_panic("APU init failed!");

  if (!S9xInitSound(0, 0))
    emu_panic("Sound init failed!");

  if (!S9xInitGFX())
    emu_panic("Graphics init failed!");

#ifdef USE_BLARGG_APU
    //S9xSetSamplesAvailableCallback(S9xAudioCallback);
#else
  S9xSetPlaybackRate(Settings.SoundPlaybackRate);
#endif
}

void audio_init() {
  emulator_control.frames_done = 0;

  for (int i = 0; i < 2; i++) {
    emulator_control.audio_buf[i] = (int16_t *) heap_caps_calloc(1, AUDIO_BUFFER_LENGTH * AUDIO_BUFFER_NUM_FRAMES * 2 * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    assert(emulator_control.audio_buf[i]);
  }

  // needs to be called prior to anything else, because "i2s_driver_install" sets up some
  // "default" GPIOs, potentially overwriting the GPIO config.
  #ifndef DEVBOARD
  emulator_control.audio_output = new i2s_audio();
  (emulator_control.audio_output)->start(PIN_I2S_BCK, PIN_I2S_WS, PIN_I2S_DOUT, AUDIO_SAMPLE_RATE, emulator_control.audio_buf[0], AUDIO_BUFFER_LENGTH * AUDIO_BUFFER_NUM_FRAMES * 2);
  #endif

}

void gfx_init() {
  for (int i = 0; i < 2; i++) {
    framebuffer[i] = (uint16_t *) heap_caps_calloc(1, FB_WIDTH * FB_HEIGHT * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    assert(framebuffer[i]);
 
    uint16_t* fb = framebuffer[i];

    // clear buffer
    for (int i = 0; i < FB_WIDTH * FB_HEIGHT; i++)
      fb[i] = 0;
  }

  if (!S9xInitDisplay())
    emu_panic("Display init failed!");

  lcd_set_fb((uint16_t *)framebuffer[1]);

}

void setup(void) {
  ESP_LOGI(TAG, "entering setup");

  pwr_init();

  audio_init();  // call before the rest

  timing_init();

  gfx_init();

  ctrl_init();

  lcd_set_fb((uint16_t *)framebuffer[0]);
  lcd_config_t lcd_config = {
    .buffer_width = FB_WIDTH,
    .buffer_height = FB_HEIGHT,
    .scale_factor = 3,
    .target_fps = TARGET_FPS,
    .prefer_vsync_over_fps = PREFER_VSYNC_OVER_FPS,
  };

  ESP_LOGE(TAG, "LCD init");
  lcd_init(lcd_config);

  init_hid();

  snes_init();

  if (!alloc_sub_zbuffer())
    emu_panic("Display init failed!");

}

void clear_screen_bufs() {
  for (int i = 0; i < FB_WIDTH * FB_HEIGHT; i++) {
    framebuffer[0][i] = 0;
    framebuffer[1][i] = 0;
  }
}

/* ------------------------- EMULATION ------------------------------*/
void emulation_loop(void *parameter) {

  // enable sound
  pwr_amp(1);

  bool menuCancelled = false;
  bool menuPressed = false;

  int frame_no = 0;
  int fps = 0;
  unsigned long fps_timer = millis();

  gbuffer_t fb_back;
  em_get_backbuffer(&fb_back);
  emumgr_menu(fb_back);
  clear_screen_bufs();
#if APU_ON_CORE1
  S9xAPUCore1Resume();   // first start of the SPC700 on the helper core
#endif
  perf_reset();

#ifdef ENABLE_FRAMEDROPPING
  int framedrop_occurred = 0;
  int32_t framedrop_balance = 0;
  uint32_t framedrop_timer = micros();
#endif

  while (1) {
    em_ctrl_button_state_update();

#ifndef DEVBOARD
    if (em_ctrl_is_pressed(BUTTON_SW)) {
#else
    if (em_ctrl_is_pressed(BUTTON_L) && em_ctrl_is_pressed(BUTTON_R)) {
#endif
      em_get_backbuffer(&fb_back);
#if APU_ON_CORE1
      S9xAPUCore1Pause();   // the menu loads/saves states and resets the emulator
#endif
      emumgr_menu(fb_back);
#if APU_ON_CORE1
      S9xAPUCore1Resume();
#endif
      // (the core clears the border rows of the frame buffer at the start of each frame)
      IPPU.RenderThisFrame = false;
#ifdef ENABLE_FRAMEDROPPING
      framedrop_balance = TARGET_FRAME_DURATION;
      framedrop_timer = micros();
#endif
      frame_no = 0;
      fps_timer = millis();
      perf_reset();
    } 
    
    {
      PERF_DECLARE_T0();
      S9xMainLoop();
      PERF_SINCE_T0(mainloop_cycles);
      PERF_INC(frames);
    }

    // the helper core mixes the audio of this frame (a plain counter: the helper polls it
    // in its busy loop, an RTOS call there would cost a critical section each time)
    __atomic_store_n(&emulator_control.frames_done, emulator_control.frames_done + 1, __ATOMIC_RELEASE);
#if !APU_ON_CORE1
    if (emulator_control.helper_task)
      xTaskNotifyGive(emulator_control.helper_task);   // the helper sleeps between jobs
#endif

    /* ---------- LCD ------------*/
    if (IPPU.RenderThisFrame) {
       em_get_backbuffer(&fb_back);
       if (emulator_state.show_fps) {
        char debug_print[20];
        itoa(fps, debug_print, 10);
        int r = (511 * (TARGET_FPS - fps)) / TARGET_FPS;
        int g = 511 - r;
        if (r > 255) r = 255;
        if (g > 255) g = 255;
        // x - 8: 240 pixel wide frame buffer (SNES columns 8..247)
        font_write_string(7, 12, 0x0, debug_print, (font_t*) OSD_FONT, fb_back);
        font_write_string(5, 10, rgb_col_888_565(r, g, 0), debug_print, (font_t*) OSD_FONT, fb_back);
      }

      draw_battery(211, 10, pwr_get_bat_level(4), fb_back);  // x - 8: 240 pixel wide frame buffer

#if SNES_PERF_STATS
      uint32_t vsync_t0 = PERF_CYCLES();
      lcd_wait_vsync();
      perf_vsync_wait_cycles += PERF_CYCLES() - vsync_t0;
#else
      lcd_wait_vsync();
#endif

      // Show the frame just drawn, draw the next one into the other buffer. The core
      // centres 224 line games (8 black rows above and below) and fills the screen in
      // 239 line mode (S9xSetupScreenPointers in gfx.c).
      uint16_t *next_fb;
      if (lcd_get_fb() == (void *)framebuffer[1]) {
        next_fb = framebuffer[1];
        lcd_set_fb((uint16_t *)framebuffer[0]);
      } else {
        next_fb = framebuffer[0];
        lcd_set_fb((uint16_t *)framebuffer[1]);
      }

      S9xSubScreenMode = emulator_state.subscreen_mode;  // see SUBSCREEN_* in snes9x/gfx.h
      S9xSetFrameBuffers((uint8_t *) next_fb, emulator_control.SubScreen);
      frame_no++;
    }

    /* ---------- LCD END------------*/

    if (millis() - fps_timer > 1000) {
      fps = (int) (frame_no * 1000 / (millis() - fps_timer));
      ESP_LOGI(TAG, "fps: %d", fps);
      perf_report(fps);
      frame_no = 0;
      fps_timer = millis();
#ifdef ENABLE_FRAMEDROPPING
      if (framedrop_occurred) {
        ESP_LOGI(TAG, "Frame drop occurred: %d frame(s) dropped.", framedrop_occurred);
        framedrop_occurred = 0;
      }
#endif
    }

    IPPU.RenderThisFrame = true;
#ifdef ENABLE_FRAMEDROPPING
    framedrop_balance += (micros() - framedrop_timer) - TARGET_FRAME_DURATION;
    framedrop_timer = micros();

    // Are we too slow
    if (framedrop_balance > TARGET_FRAME_DURATION / 2) // fcipaq: TODO: what amount is best?
      IPPU.RenderThisFrame = false;
    
    if (framedrop_balance < 200)  // margin
      framedrop_balance = 0;
#endif

  }  
}

/* ------------------------- HELPER CORE ------------------------------*/
// Runs on CPU 0 (the emulation runs on CPU 1). Like core 1 of the RP2350 build it never
// blocks while a game runs (APU_ON_CORE1): it runs the SPC700, picks up render jobs and,
// interleaved with that, mixes one audio frame per emulated frame in small chunks.
// Without APU_ON_CORE1 it sleeps until a frame is done or a render job is posted.
void helper_loop() {
  enum { AUDIO_WAIT_FRAME, AUDIO_MIX, AUDIO_ENQUEUE } audio_state = AUDIO_WAIT_FRAME;
  int mix_pos = 0;

  int cur_audio_buf = 0;
  uint32_t frames_mixed = 0;

  uint32_t audio_timer = millis();
  int audio_frame_cnt = 0;
  int audio_frame_no = 0;

  while(1) {
    bool busy = false;
#if SNES_PERF_STATS
    uint32_t pass_t0 = PERF_CYCLES();   // passes with nothing to do count as idle (perf_stats.h)
#endif

#if APU_ON_CORE1
    if (S9xAPUCore1PollPause())
      continue;
#endif
#if RENDER_ON_CORE1
    // the emulation core hands over part of each batch of lines (snes9x/render_core1.h)
    {
      PERF_DECLARE_T0();
      if (S9xRenderCore1Poll()) {
        PERF_SINCE_T0(h_render_cycles);
        PERF_INC(h_render_jobs);
        continue;
      }
    }
#endif
#if APU_ON_CORE1
    {
      PERF_DECLARE_T0();
      int n = S9xAPUCore1Run();
      if (n > 0) {
        PERF_SINCE_T0(h_apu_cycles);
        PERF_ADD(h_apu_instr, n);
        busy = true;
      }
    }
#endif

    int16_t* audio_frame = &(emulator_control.audio_buf[cur_audio_buf][AUDIO_BUFFER_LENGTH * 2 * audio_frame_no]);

    switch (audio_state) {
      case AUDIO_WAIT_FRAME:
        // one audio frame per emulated frame (frames are skipped if the helper falls behind)
        if (__atomic_load_n(&emulator_control.frames_done, __ATOMIC_ACQUIRE) != frames_mixed) {
          frames_mixed = emulator_control.frames_done;
          mix_pos = 0;
          audio_state = AUDIO_MIX;
          busy = true;
        }
        break;

      case AUDIO_MIX: {
        PERF_DECLARE_T0();
        if (emulator_state.volume == 0) {
          for (int i = 0; i < AUDIO_BUFFER_LENGTH * 2; i++)
            audio_frame[i] = 0;
          mix_pos = AUDIO_BUFFER_LENGTH * 2;
        } else {
          int n = AUDIO_BUFFER_LENGTH * 2 - mix_pos;
          if (n > AUDIO_MIX_CHUNK)
            n = AUDIO_MIX_CHUNK;
          S9xMixSamples(audio_frame + mix_pos, n);
          mix_pos += n;
          if (mix_pos >= AUDIO_BUFFER_LENGTH * 2)
            for (int i = 0; i < AUDIO_BUFFER_LENGTH * 2; i++)
              audio_frame[i] /= 11 - emulator_state.volume;
        }
        PERF_SINCE_T0(h_mix_cycles);
        busy = true;

        if (mix_pos >= AUDIO_BUFFER_LENGTH * 2) {
          audio_frame_cnt++;
          // (millis() takes a lock, so it is not called in the busy loop)
          if (millis() - audio_timer > 1000) {
            if (emulator_state.volume != 0)
              ESP_LOGI(TAG, "audio fps: %d", (int)(audio_frame_cnt * 1000 / (millis() - audio_timer)));
            audio_frame_cnt = 0;
            audio_timer = millis();
          }
          audio_frame_no++;
          if (audio_frame_no == AUDIO_BUFFER_NUM_FRAMES)
            audio_state = AUDIO_ENQUEUE;
          else
            audio_state = AUDIO_WAIT_FRAME;
        }
        break;
      }

      case AUDIO_ENQUEUE:
#ifndef DEVBOARD
        if (!(emulator_control.audio_output)->try_set_next_buffer(emulator_control.audio_buf[cur_audio_buf]))
          break;  // the I2S writer still plays the other buffer
#endif
        cur_audio_buf++;
        cur_audio_buf = cur_audio_buf % 2;
        audio_frame_no = 0;
        audio_state = AUDIO_WAIT_FRAME;
        busy = true;
        break;
    }

#if !APU_ON_CORE1
    // nothing to do: sleep until the next frame is done or a render job is posted
    // (the I2S writer frees the other buffer within a frame, so poll again after a tick)
    if (!busy)
      ulTaskNotifyTake(pdTRUE, 1);
#endif
#if SNES_PERF_STATS
    if (!busy)
      PERF_ADD(h_idle_cycles, PERF_CYCLES() - pass_t0);
#endif
    (void) busy;
  }
}

/* ------------------------- MAIN ------------------------------*/

// freeRTOS calls app_main from C
extern "C" {
  extern void app_main();
}

void app_main(void) {
  
  setup();

  // this task (CPU 0) becomes the helper core, see helper_loop()
  emulator_control.helper_task = xTaskGetCurrentTaskHandle();

  xTaskCreatePinnedToCore(
    emulation_loop,   /* Function to implement the task */
    "emulation_loop", /* Name of the task */
    4096,          /* Stack size in words */
    NULL,          /* Task input parameter */
    18,             /* Priority of the task */
    NULL,          /* Task handle. */
    1);            /* Core where the task should run */

  helper_loop();
}