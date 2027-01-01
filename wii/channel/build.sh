#!/bin/sh
# Builds what the channel runs, build/launcher.dol and build/start.bin, inside
# devkitPro's environment. make_channel.py makes the channel out of them. The app goes
# in as well, so this builds that first.
set -e
export DEVKITPRO=/opt/devkitpro DEVKITPPC=/opt/devkitpro/devkitPPC
export PATH="$DEVKITPRO/tools/bin:$DEVKITPPC/bin:$PATH"
cd "$(dirname "$0")"
sh ../build.sh
mkdir -p build
gzip -9 -n -c ../boot.dol > build/app.gz
# 0.7 is 7, and 1.2 is 1002: launcher.c reads the one on the card the same way.
version=$(sed -n 's/.*<version>\([0-9]*\)\.\([0-9]*\)<.*/\1 \2/p' ../hbc/meta.xml | { read -r a b; echo $((a * 1000 + b)); })
powerpc-eabi-gcc -O2 -Wall -Wextra -DGEKKO -mrvl -mcpu=750 -meabi -mhard-float -DVERSION=$version -I"$DEVKITPRO/libogc/include" -I"$DEVKITPRO/portlibs/ppc/include" \
	launcher.c hand_over.S -L"$DEVKITPRO/libogc/lib/wii" -L"$DEVKITPRO/portlibs/ppc/lib" -lz -lfat -logc -lm -o build/launcher.elf
elf2dol build/launcher.elf build/launcher.dol
# Where it starts is at 0xE0 in the file.
entry=0x$(od -An -tx1 -j224 -N4 build/launcher.dol | tr -d ' ')
powerpc-eabi-gcc -mcpu=750 -nostdlib -Wl,-Ttext=0x3400 -Wa,--defsym,LAUNCHER=$entry start.S -o build/start.elf
powerpc-eabi-objcopy -O binary -j .text build/start.elf build/start.bin
echo "version $version, launcher starts at $entry"; ls -l build/launcher.dol build/start.bin
