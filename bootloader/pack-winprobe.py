#!/usr/bin/env python3
import hashlib, struct, sys, os

PAYLOAD_OFF = 0x200000
HERE = os.path.dirname(os.path.abspath(__file__))

def up(x, a):
    return (x + a - 1) & ~(a - 1)

def parse(b):
    if b[:8] != b'ANDROID!':
        sys.exit('not an Android boot image')
    ver = struct.unpack_from('<I', b, 40)[0]
    if ver >= 3:
        ksz, rsz = struct.unpack_from('<II', b, 8)
        page = 4096
        secs = [('kernel', ksz), ('ramdisk', rsz)]
        if ver >= 4:
            secs.append(('bootsig', struct.unpack_from('<I', b, 1580)[0]))
        return ver, page, secs, None
    ksz, kaddr, rsz, raddr, ssz, saddr, tags, page =         struct.unpack_from('<IIIIIIII', b, 8)
    secs = [('kernel', ksz), ('ramdisk', rsz), ('second', ssz)]
    if ver >= 1:
        secs.append(('recovery_dtbo', struct.unpack_from('<I', b, 1632)[0]))
    if ver >= 2:
        secs.append(('dtb', struct.unpack_from('<I', b, 1648)[0]))
    return ver, page, secs, dict(kaddr=kaddr, raddr=raddr)

def main():
    if len(sys.argv) != 4:
        sys.exit(f'usage: {sys.argv[0]} STOCK_BOOT.img OUT_BOOT.img PAYLOAD.bin')

    src, dst, payload_file = sys.argv[1:]
    b = bytearray(open(src, 'rb').read())

    ver, page, _, _ = parse(b)
    if page == 0:
        sys.exit('invalid page size')

    # Read Android boot header fields directly.
    kernel_size = struct.unpack_from('<I', b, 8)[0]
    ramdisk_size = struct.unpack_from('<I', b, 16)[0]
    second_size = struct.unpack_from('<I', b, 24)[0]
    dtb_size = struct.unpack_from('<I', b, 40)[0]

    kernel_off = page
    ramdisk_off = up(kernel_off + kernel_size, page)
    second_off = up(ramdisk_off + ramdisk_size, page)
    dtb_off = up(second_off + second_size, page)

    payload = bytearray(open(payload_file, 'rb').read())

    if len(payload) > PAYLOAD_OFF:
        sys.exit('winprobe larger than 2 MiB')

    newk = bytes(payload).ljust(PAYLOAD_OFF, b'\0')

    # Preserve the original kernel size slot/layout while replacing its contents.
    if len(newk) > kernel_size:
        sys.exit(f'winprobe area ({len(newk):#x}) exceeds original kernel area ({kernel_size:#x})')

    newk = newk.ljust(kernel_size, b'\0')

    b[kernel_off:kernel_off + kernel_size] = newk

    # Update kernel SHA-256 in the header.
    digest = hashlib.sha256(newk).digest()
    struct.pack_into('32s', b, 576, digest)

    open(dst, 'wb').write(b)
    print(f'wrote {dst}')
    print(f'kernel offset: {kernel_off:#x}')
    print(f'kernel size:   {kernel_size:#x}')
    print(f'payload size:  {len(payload):#x}')

if __name__ == '__main__':
    main()
