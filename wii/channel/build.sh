#!/bin/sh
# Builds what the channel runs, build/launcher.dol and build/start.bin, inside
# devkitPro's environment. make_channel.py makes the channel out of them.
set -e
export DEVKITPRO=/opt/devkitpro DEVKITPPC=/opt/devkitpro/devkitPPC
export PATH="$DEVKITPRO/tools/bin:$DEVKITPPC/bin:$PATH"
cd "$(dirname "$0")"
mkdir -p build
powerpc-eabi-gcc -O2 -Wall -Wextra -DGEKKO -mrvl -mcpu=750 -meabi -mhard-float -I"$DEVKITPRO/libogc/include" \
	launcher.c hand_over.S -L"$DEVKITPRO/libogc/lib/wii" -lfat -logc -lm -o build/launcher.elf
elf2dol build/launcher.elf build/launcher.dol
# Where it starts is at 0xE0 in the file.
entry=0x$(od -An -tx1 -j224 -N4 build/launcher.dol | tr -d ' ')
powerpc-eabi-gcc -mcpu=750 -nostdlib -Wl,-Ttext=0x3400 -Wa,--defsym,LAUNCHER=$entry start.S -o build/start.elf
powerpc-eabi-objcopy -O binary -j .text build/start.elf build/start.bin
echo "launcher starts at $entry"; ls -l build/launcher.dol build/start.bin
