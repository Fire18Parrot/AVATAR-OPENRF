#!/bin/bash
# Fetches wifi-sdr and devourer, puts our changes in and assembles the program for the adapter's chip, all below build/ (not in the repository).
# Needs: git, python3, binutils-mipsel-linux-gnu, xxd. Then: ./build.sh
set -e; cd "$(dirname "$0")"; H=$PWD; B=$H/build/wifi-sdr
[ -d "$B/.git" ] || git clone -q https://github.com/gilankpam/wifi-sdr "$B"
# A fixed version: changes.patch fits only this one.
cd "$B"; git checkout -q -f 3cb238eb8c0607e85bbb63614ffc7886f795b182; git submodule update -q --init external/devourer; git -C external/devourer checkout -q -f .
git apply "$H/radio/changes.patch"
mkdir -p web fw; cp "$H"/radio/{txlab.cpp,txlab.h,recorder.h} web/; cp -r "$H/radio/txlab" web/
python3 - "$H/../../app/src/main/assets/tables.bin" web/txlab/tables_bin.h <<'EOF'
import sys
b = open(sys.argv[1], 'rb').read()
open(sys.argv[2], 'w').write('unsigned char tables_bin[] = {' + ','.join(map(str, b)) + '};\nunsigned int tables_bin_len = %d;\n' % len(b))
EOF
asm() { mipsel-linux-gnu-as -EL -march=mips32r2 -mips16 -mmips16e2 -I src/fw "src/fw/$1.S" -o "fw/$1.o"; mipsel-linux-gnu-ld -EL -Ttext="$2" -e _start -o "fw/$1.elf" "fw/$1.o"; mipsel-linux-gnu-objcopy -O binary -j .text "fw/$1.elf" "fw/$1.bin"; (cd fw && xxd -i "$1.bin" "$1.h"); }
# The addresses are the places in the chip's memory where each program is put; they have to match the ones in wifi-sdr's sources.
asm stream8822b 0x80000230; asm stream8822b_res 0x800249c0; asm stream8822c 0x8003003c
echo "ready: $B"
