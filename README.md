# This is Snes9x running on Pico Held 2 ESP32-P4 edition

(ESP32-P4-Function-EV-Board is also supported)

This is based on [this](https://github.com/ducalex/retro-go/) repo.

Features:

- Snes9x emualtion
- load/save state support with thumbnails
- brightness/volume adjustment
- battery status indicator
- some settings available
- Limited USB-HID controller support

Building:

Tested on ESP-IDF v5.4

- Pick your hardware platform (in components/engine/hwcfg.h)
- Just build and flash with ESP-IDF (idf.py flash)
- Optional: the dual core features can be switched off in `idf.py menuconfig` > "Snes9x" (see below)

## Performance notes

The speed optimizations of the RP2350 build (https://github.com/fcipaq-perplexity/picoheld2_rp2350_snes9x) are ported to this core. The emulation (65816, PPU) runs on CPU 1; CPU 0 runs a helper task (`helper_loop()` in `main/main.cpp`). In the snes9x sources "core 0" is the emulation core and "core 1" the helper core, as in the RP2350 build.

- **SPC700 on the helper core** (`CONFIG_SNES_APU_ON_CORE1`, default on): the sound CPU runs in parallel with the 65816. The emulation core publishes its cycle count after every instruction and the helper runs the SPC700 up to that point, so the APU never runs ahead of the CPU. When the 65816 accesses the APU ports ($2140-$217F) it first waits until the APU has caught up, so port communication behaves as in the original lockstep code. The SPC700 timers and the audio mixing (in small chunks) also run on the helper core. With this option CPU 0 is busy all the time while a game runs (the helper polls; it pauses in the menu). Switch it off to get the old lockstep behaviour back.
- **Rendering on both cores** (`CONFIG_SNES_RENDER_ON_CORE1`, default on): every batch of lines the PPU renderer draws is split; the emulation core draws the upper part, the helper core the lower part at the same time (emulation is stopped meanwhile, so the result is identical to one core). The helper runs a second copy of the renderer (`components/snes9x/render_core1.c`, mostly from flash, hottest functions in IRAM) with its own render state. If the helper is busy, the emulation core draws the rest itself; the split adapts to the speed of both cores. The tile cache has separate slots per colour depth so both cores can fill it at once.
- **First 8 kB of WRAM in internal RAM** (`S9xLowRAM`): direct page and stack are the hottest SNES memory, so they don't go through PSRAM. `Memory.RAM[0..0x1FFF]` is only filled when a state is saved.
- **240 x 240 output**: the 720 x 720 LCD shows 240 x 240 pixels at 3x, i.e. SNES columns 8..247. The renderer only draws those 240 columns into a 240 x 240 frame buffer; 224 line games are centred with 8 black lines above and below, games using the 239 line (overscan) mode fill the screen. Hi-res modes 5/6 are drawn at half width, interlace shows one field. See `SNES_VIS_*` in `components/snes9x/gfx.h`.
- **Sub screen** (menu: Options > Subscreen memory): by default the sub screen shares the frame buffer with the main screen. That is fast and fine for most games, but **some games show graphics glitches with colour math (transparency, fades, shadows) in this mode. If a game shows such glitches, switch "Subscreen memory" in the menu** to:
  - "PSRAM for colour math": a separate sub screen buffer in PSRAM, used only for lines with colour math, or
  - "PSRAM": always the separate buffer.

  Both cost speed because of the PSRAM accesses.
- The sub z buffer goes to internal RAM if at least 64 kB of internal RAM would be left (else PSRAM, as before). The boot log says where it went and how much internal RAM is left.
- Subtractive half colour math (e.g. Donkey Kong Country) no longer crashes (`COLOR_SUB1_2` in `gfx.h`).

`tools/host_render_test` runs the core on the PC and checks the renderer against the previous one and the dual core features against the single core build (see its README).
