/* Host test harness: run a ROM for N frames, dump the visible picture (SNES columns 8..247)
 * of every frame. Built twice: REF (original 256 wide renderer) and NEW (240 wide, clipped).
 * ESP32 port of tools/host_render_test of the RP2350 build. The helper core (CPU 0 on the
 * ESP32-P4, "core 1" in the snes9x sources) is a thread: it picks up render jobs
 * (RENDER_ON_CORE1) and runs the SPC700 and the audio mixing (APU_ON_CORE1). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "snes9x.h"
#include "memmap.h"
#include "apu.h"
#include "soundux.h"
#include "gfx.h"
#include "display.h"
#include "cpuexec.h"
#include "ppu.h"
#if RENDER_ON_CORE1 || APU_ON_CORE1
#include <pthread.h>
#include "render_core1.h"
#include "apu_core1.h"
#define HELPER_THREAD 1
static volatile int core1_run = 1;
static int16_t snd[4096];
static volatile int mix_request;   /* APU_ON_CORE1: the helper mixes the audio of a frame */
static void* core1_thread(void* arg)
{
   (void) arg;
   while (core1_run)
   {
#if APU_ON_CORE1
      if (S9xAPUCore1PollPause())
         continue;
#endif
#if RENDER_ON_CORE1
      if (S9xRenderCore1Poll())
         continue;
#endif
#if APU_ON_CORE1
      S9xAPUCore1Run();
      if (__atomic_load_n(&mix_request, __ATOMIC_ACQUIRE))
      {
         S9xMixSamples(snd, 640);
         __atomic_store_n(&mix_request, 0, __ATOMIC_RELEASE);
      }
#endif
      /* spin like the helper core does */
   }
   return NULL;
}
#else
static int16_t snd[4096];
#endif

static int frame_no;
bool overclock_cycles = false;
int one_c = 4, slow_one_c = 5, two_c = 6;
uint32_t S9xReadJoypad(int32_t port)
{
   if (port) return 0;
   /* deterministic input: start now and then, then run right and jump */
   int f = frame_no;
   uint32_t j = 0;
   if ((f % 120) >= 60 && (f % 120) < 66) j |= SNES_START_MASK;
   if (f > 200) j |= SNES_RIGHT_MASK;
   if (f > 200 && (f % 40) < 10) j |= SNES_B_MASK;
   if ((f % 300) > 250) j |= SNES_LEFT_MASK | SNES_A_MASK | SNES_UP_MASK;
   if ((f % 500) > 450) j |= SNES_DOWN_MASK | SNES_X_MASK | SNES_TR_MASK;
   return j | 0x80000000;
}
bool S9xReadMousePosition(int32_t w, int32_t* x, int32_t* y, uint32_t* b) { return false; }
bool S9xReadSuperScopePosition(int32_t* x, int32_t* y, uint32_t* b) { return false; }
bool JustifierOffscreen(void) { return true; }
void JustifierButtons(uint32_t* j) {}

#define GUARD 4096
static uint8_t* guarded(size_t n)
{
   uint8_t* p = malloc(n + 2 * GUARD);
   memset(p, 0xA5, n + 2 * GUARD);
   return p + GUARD;
}
static int check_guard(uint8_t* p, size_t n, const char* name)
{
   int bad = 0;
   for (int i = 1; i <= GUARD; i++) if (p[-i] != 0xA5) { bad++; }
   for (size_t i = 0; i < GUARD; i++) if (p[n + i] != 0xA5) { bad++; }
   if (bad) printf("GUARD VIOLATION %s: %d bytes\n", name, bad);
   return bad;
}

int main(int argc, char** argv)
{
   if (argc < 4) { fprintf(stderr, "usage: rom frames out\n"); return 2; }
   int frames = atoi(argv[2]);
   FILE* out = fopen(argv[3], "wb");

   Settings.CyclesPercentage = 100;
   Settings.H_Max = SNES_CYCLES_PER_SCANLINE;
   Settings.FrameTimePAL = 20000;
   Settings.FrameTimeNTSC = 16667;
   Settings.ControllerOption = SNES_JOYPAD;
   Settings.HBlankStart = (256 * Settings.H_Max) / SNES_HCOUNTER_MAX;
   Settings.SoundPlaybackRate = 16000;
   Settings.DisableSoundEcho = false;
   Settings.InterpolatedSound = true;
   Memory.ROM = NULL;
   if (!S9xInitMemory()) return 1;

#ifdef NEW
   size_t fbsz = SNES_VIS_WIDTH * SNES_FB_HEIGHT * 2, zsz = SNES_VIS_WIDTH * SNES_HEIGHT_EXTENDED;
   uint8_t* fb = guarded(fbsz);
   uint8_t* zb = guarded(zsz);
   uint8_t* szb = guarded(zsz);
   S9xFrameBuffer = fb; S9xSubFrameBuffer = NULL; S9xZBufferMem = zb; S9xSubZBufferMem = szb;
   GFX.Pitch = SNES_VIS_WIDTH * 2;
   GFX.ZPitch = SNES_VIS_WIDTH;
   GFX.Screen = GFX.SubScreen = fb; GFX.ZBuffer = zb; GFX.SubZBuffer = szb;
#else
   size_t fbsz = 256 * 240 * 2, zsz = 256 * 240;
   uint8_t* fb = guarded(fbsz);
   uint8_t* zb = guarded(zsz);
   uint8_t* szb = guarded(zsz);
   GFX.Pitch = 256 * 2;
   GFX.ZPitch = 256;
   GFX.Screen = GFX.SubScreen = fb; GFX.ZBuffer = zb; GFX.SubZBuffer = szb;
#endif
   if (!S9xInitAPU()) return 1;
   if (!S9xInitSound(0, 0)) return 1;
   if (!S9xInitGFX()) return 1;

   FILE* f = fopen(argv[1], "rb");
   if (!f) return 1;
   Memory.ROM = Memory.PSRAM;
   Memory.ROM_Size = fread(Memory.ROM, 1, MAX_ROM_SIZE, f);
   fclose(f);
   S9xReset();
   if (!LoadROM(NULL)) { printf("LoadROM failed\n"); return 1; }
   S9xSetPlaybackRate(Settings.SoundPlaybackRate);

#if HELPER_THREAD
#if RENDER_ON_CORE1 && defined(RENDER_SPLIT_TEST)
   extern int render_test_share, render_test_serial;
#if !APU_ON_CORE1   /* with the APU thread, render jobs are always picked up by the thread */
   if (getenv("SHARE")) { render_test_share = atoi(getenv("SHARE")); render_test_serial = 1; core1_run = 0; }
#endif
#endif
   pthread_t th;
   pthread_create(&th, NULL, core1_thread, NULL);
#if APU_ON_CORE1
   S9xAPUCore1Resume();
#endif
#endif
   int violations = 0, modes = 0;
   for (frame_no = 0; frame_no < frames; frame_no++)
   {
      IPPU.RenderThisFrame = true;
      memset(fb, 0x55, fbsz);  /* catch pixels that are never written */
#ifdef NEW
      {
         static uint8_t* subbuf = NULL;   /* SUBBUF=1: separate sub screen buffer (the PSRAM option) */
         if (getenv("SUBBUF") && !subbuf)
            subbuf = guarded(fbsz);
         if (getenv("SUBMODE"))   /* SUBSCREEN_* in gfx.h */
            S9xSubScreenMode = atoi(getenv("SUBMODE"));
         S9xSetFrameBuffers(fb, subbuf);
         if (subbuf) violations += check_guard(subbuf, fbsz, "subscreen");
      }
#endif
      S9xMainLoop();
#if APU_ON_CORE1
      __atomic_store_n(&mix_request, 1, __ATOMIC_RELEASE);
      while (__atomic_load_n(&mix_request, __ATOMIC_ACQUIRE))
         ;
#else
      S9xMixSamples(snd, 640);
#endif
      modes |= 1 << PPU.BGMode;
      int h = IPPU.RenderedScreenHeight;
      uint16_t row[240];
      fwrite(&h, 4, 1, out);
      int bgmode = PPU.BGMode; fwrite(&bgmode, 4, 1, out);
      for (int y = 0; y < h; y++)
      {
#ifdef NEW
         int top = (h < SNES_FB_HEIGHT - 1) ? (SNES_FB_HEIGHT - h) / 2 : 0;
         memcpy(row, fb + ((top + y) * 240) * 2, 480);
#else
         memcpy(row, fb + (y * 256 + 8) * 2, 480);
#endif
         fwrite(row, 2, 240, out);
      }
#ifdef NEW
      /* full 240x240 frame incl. borders for inspection */
      fwrite(fb, 1, fbsz, out);
#endif
      violations += check_guard(fb, fbsz, "fb") + check_guard(zb, zsz, "zbuf") + check_guard(szb, zsz, "subzbuf");
   }
#if HELPER_THREAD
   /* (not S9xAPUCore1Pause(): the thread would wait in the pause loop for a resume) */
   core1_run = 0;
   pthread_join(th, NULL);
#endif
#if RENDER_ON_CORE1
   printf("split: batches %u single %u taken_back %u share %u/256 min_us %u\n", S9xRenderSplitStats.batches,
          S9xRenderSplitStats.single, S9xRenderSplitStats.taken_back, S9xRenderSplitStats.share, S9xRenderSplitStats.min_us);
#endif
   fclose(out);
   printf("frames %d modes 0x%x violations %d\n", frames, modes, violations);
   return violations ? 3 : 0;
}
