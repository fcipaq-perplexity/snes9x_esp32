# Host render test

Runs the snes9x core on the PC (ESP-IDF headers are stubbed in `stub/`) and compares
the 240 pixel wide renderer with a 256 pixel wide reference core, frame by frame, on
the visible columns 8..247. It also checks for writes outside the frame/z buffers
(guard bytes), pixels that were never written, and that the border rows of 224 line
games are black. Port of `tools/host_render_test` of the RP2350 build.

```
# reference: the core before the speed optimizations (256 pixel wide renderer)
mkdir ref && git archive 0c3a9a1 components/snes9x | tar -x -C ref
./build.sh $PWD/ref/components/snes9x h_ref
./build.sh $PWD/../../components/snes9x h_new -DNEW

./h_ref game.sfc 900 ref.bin
./h_new game.sfc 900 new.bin     # exit code 3 = guard violation
mkdir -p out && python3 compare.py ref.bin new.bin game out   # numpy + pillow; writes out/game.png
```

Dual core features: the helper core (CPU 0 on the ESP32-P4, "core 1" in the snes9x
sources) is a thread. The output must be identical to the single core build:

```
# rendering on both cores (RENDER_SPLIT_MIN_US=0: split even the small batches a fast PC renders)
./build.sh $PWD/../../components/snes9x h_split "-DNEW -DRENDER_ON_CORE1=1 -DRENDER_SPLIT_TEST -DRENDER_SPLIT_MIN_US=0"
./h_split game.sfc 900 b.bin; cmp new.bin b.bin                # threads
SHARE=128 ./h_split game.sfc 900 b.bin; cmp new.bin b.bin      # fixed split, serial

# SPC700 + audio mixing on the helper thread
./build.sh $PWD/../../components/snes9x h_apu "-DNEW -DAPU_ON_CORE1=1"
./h_apu game.sfc 900 c.bin; cmp new.bin c.bin

# both (as on the device)
./build.sh $PWD/../../components/snes9x h_both "-DNEW -DAPU_ON_CORE1=1 -DRENDER_ON_CORE1=1 -DRENDER_SPLIT_TEST -DRENDER_SPLIT_MIN_US=0"
./h_both game.sfc 900 d.bin; cmp new.bin d.bin
```

`SUBBUF=1` provides a separate sub screen buffer (PSRAM on the device); `SUBMODE=0/1/2`
selects how it is used (`SUBSCREEN_*` in `components/snes9x/gfx.h`: never (shared,
default) / only for batches with colour math / always).

The frame dumps are large (about 140 MB for 600 frames).

Test ROMs are not included. The 164 test ROMs from github.com/PeterLemon/SNES (PPU: BG
maps, HDMA, windows, mosaic, Mode 7, hi-res, interlace; CPU, DMA, SPC700, ...) were used,
600 frames each:
- 127 ROMs run in both cores: all render identically to the reference, and all dual core
  variants above (threads, SHARE=128/40, SUBBUF=1 SUBMODE=1, APU thread, both) are bit
  identical to the single core build. No guard violations, unwritten pixels or border errors.
- Hi-res (drawn at half width) and interlace (one field) differ by design. On these the
  reference core writes outside its 256 x 240 frame buffer (guard violation, exit code 3).
- The SuperFX (GSU) and MSU-1 ROMs crash in the reference core as well (a DMA from memory
  this core does not emulate; AddressSanitizer shows the same invalid access in both cores).

`-fsanitize=thread` (CFLAGS=-fsanitize=thread ./build.sh ...) reports the tile cache race
(two threads converting the same tile, identical data) and the APU hand-over, which uses
volatile variables and fences that ThreadSanitizer does not model (apu_core1.h).
