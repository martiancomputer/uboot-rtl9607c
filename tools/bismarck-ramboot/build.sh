#!/bin/sh
set -eu
: "${CROSS_COMPILE:?Set CROSS_COMPILE to the MIPS big-endian toolchain prefix}"
src=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
out=${1:?Pass an output directory}
mkdir -p "$out"
out=$(CDPATH= cd -- "$out" && pwd)
export SOURCE_DATE_EPOCH=0
flags='-Os -EB -mips32r2 -mabi=32 -msoft-float -mno-abicalls -fno-pic -fno-pie -G0 -ffreestanding -fno-builtin -fno-stack-protector -fno-asynchronous-unwind-tables -fstack-usage -Wall -Wextra -Werror'
"${CROSS_COMPILE}gcc" $flags -ffile-prefix-map="$src"=. -c "$src/receiver.c" -o "$out/receiver.o"
"${CROSS_COMPILE}gcc" $flags -c "$src/entry.S" -o "$out/entry.o"
"${CROSS_COMPILE}ld" -EB --build-id=none -T "$src/receiver.ld" -Map "$out/receiver.map" -o "$out/receiver.elf" "$out/entry.o" "$out/receiver.o"
"${CROSS_COMPILE}objcopy" -O binary "$out/receiver.elf" "$out/receiver.bin"
"${CROSS_COMPILE}objdump" -dr "$out/receiver.elf" > "$out/receiver.dis"
"${CROSS_COMPILE}readelf" -h -l -S "$out/receiver.elf" > "$out/receiver.memory-map.txt"
"${CROSS_COMPILE}nm" -n "$out/receiver.elf" > "$out/receiver.symbols"
"${CROSS_COMPILE}gcc" --version | head -1 > "$out/compiler.txt"
sha256sum "$out/receiver.bin" "$out/receiver.elf"
