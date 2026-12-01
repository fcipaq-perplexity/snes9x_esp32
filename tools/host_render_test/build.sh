#!/bin/sh
# Build the snes9x core for the PC with the render test harness.
#   build.sh <snes9x source dir> <output binary> [defines]
# -DNEW: the 240 pixel wide renderer; without: the old 256 wide core (reference)
# Dual core features (the helper core is a thread):
#   -DRENDER_ON_CORE1=1 -DRENDER_SPLIT_TEST   split rendering (SHARE=n runs it serially with a fixed split)
#   -DAPU_ON_CORE1=1                          SPC700 + audio mixing on the helper thread
# Without them both are off (sdkconfig.h is a stub).
cd "$(dirname "$0")"
SRC=$1
FILES="apu.c clip.c dma.c getset.c obc1.c spc700.c cpu.c dsp1.c gfx.c ppu.c srtc.c c4.c cpuexec.c dsp1emu.c globals.c save.c tile.c c4emu.c cpuops.c dsp2emu.c memmap.c soundux.c"
for f in render_core1.c render_split.c apu_core1.c; do [ -f $SRC/$f ] && FILES="$FILES $f"; done
OBJS=""
OBJ=obj_$(basename $2)
mkdir -p $OBJ
for f in $FILES; do
  gcc -O2 -g -w -fno-strict-aliasing $CFLAGS -include stub/host_stub.h -Istub -I$SRC $3 -c $SRC/$f -o $OBJ/$f.o || exit 1
  OBJS="$OBJS $OBJ/$f.o"
done
gcc -O2 -g -w $CFLAGS -include stub/host_stub.h -Istub -I$SRC $3 -c harness.c -o $OBJ/harness.o || exit 1
gcc $CFLAGS -o $2 $OBJS $OBJ/harness.o -lm -lpthread
