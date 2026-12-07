#!/bin/sh
# QEMU check of the mainline hand-over (needs clang, ld.lld, llvm-objcopy, qemu-system-aarch64, a DTB as $1).
# Expect:  P0000000080200000 (entry, 2 MiB aligned)  D<dtb addr>  M00000000EDFE0DD0 (DTB magic)  T..BB  Z0..0  F..3C0
set -e; cd "$(dirname "$0")"; T=${TMPDIR:-/tmp}/mlt; mkdir -p $T
CF="--target=aarch64-none-elf"
for n in fakeml mainline_wrap; do clang $CF -c $n.S -o $T/$n.o; ld.lld -Ttext=0 --no-dynamic-linker $T/$n.o -o $T/$n.elf; llvm-objcopy -O binary $T/$n.elf $T/$n.bin; done
python3 - "$T" <<'P'
import struct,sys
T=sys.argv[1]; up=lambda n,a=4096:(n+a-1)//a*a
k=bytearray(0x200000-0x1000); k[0x38:0x3c]=b'ARM\x64'; r=b'R'*0x10000
h=bytearray(4096); h[:8]=b'ANDROID!'; struct.pack_into('<II',h,8,len(k),len(r)); struct.pack_into('<I',h,40,4); struct.pack_into('<I',h,1580,0)
open(T+'/fake_v4.img','wb').write(bytes(h)+bytes(k).ljust(up(len(k)),b'\0')+r.ljust(up(len(r)),b'\0'))
P
python3 ../pack.py $T/fake_v4.img $T/out.img --image $T/fakeml.bin --dtb "$1" --delay-ms 0 --no-fb --no-regs | tail -1
python3 - "$T" <<'P'
import struct,sys
T=sys.argv[1]; b=open(T+'/out.img','rb').read(); n=struct.unpack_from('<I',b,8)[0]; s=bytearray(b[4096:4096+n])
struct.pack_into('<I',s,0x4c,1|2|32)   # QEMU has no DECON: skip fb, reads and trigger
open(T+'/payload.bin','wb').write(s)
P
timeout 15 qemu-system-aarch64 -M virt -cpu cortex-a55 -m 2G -display none -monitor none -serial stdio \
  -device loader,file=$T/mainline_wrap.bin,addr=0x80000000,cpu-num=0 -device loader,file=$T/payload.bin,addr=0x800b8000 || true
