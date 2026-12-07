#!/bin/sh
set -e
cd "$(dirname "$0")"
CF="--target=aarch64-none-elf -ffreestanding -fno-builtin -fno-pic -fno-pie -mcmodel=tiny \
    -mgeneral-regs-only -mstrict-align -fno-jump-tables -fno-stack-protector -O2 -Wall"
clang $CF -c stub.S -o stub_s.o
clang $CF -c stub.c -o stub_c.o
ld.lld -T stub.ld --no-dynamic-linker -z norelro stub_s.o stub_c.o -o stub.elf
if command -v llvm-objcopy >/dev/null; then
	llvm-objcopy -O binary stub.elf stub.bin
else
	aarch64-linux-gnu-objcopy -O binary stub.elf stub.bin
fi
echo "stub.bin: $(wc -c < stub.bin) bytes"
# no relocations may remain (position independence check)
if command -v llvm-readelf >/dev/null; then
	llvm-readelf -r stub_s.o stub_c.o | grep -E 'ABS64|ABS32' || true
else
	aarch64-linux-gnu-readelf -r stub_s.o stub_c.o | grep -E 'ABS64|ABS32' || true
fi
