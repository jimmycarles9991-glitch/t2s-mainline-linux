#!/usr/bin/env python3
"""pack.py STOCK_BOOT.img OUT_BOOT.img [--delay-ms N] [--no-fb]

Replaces the kernel section of an Android boot.img (header v0-v4) with
[probe stub padded to 2 MiB][stock kernel]. Everything else (ramdisk, dtb, cmdline,
trailing data such as the Samsung SEANDROIDENFORCE tag) is carried over unchanged.
The stub jumps to base+0x200000 with x0-x3 untouched, so the stock kernel keeps its
2 MiB alignment relation to kernel_addr.  Nothing is flashed by this script.
"""
import hashlib, struct, sys, os

PAYLOAD_OFF = 0x200000
HERE = os.path.dirname(os.path.abspath(__file__))

def up(n, a): return (n + a - 1) // a * a

def parse(b):
    if b[:8] != b'ANDROID!': sys.exit('not an Android boot image')
    ver = struct.unpack_from('<I', b, 40)[0]
    if ver >= 3:
        ksz, rsz = struct.unpack_from('<II', b, 8)
        page = 4096
        secs = [('kernel', ksz), ('ramdisk', rsz)]
        if ver >= 4: secs.append(('bootsig', struct.unpack_from('<I', b, 1580)[0]))
        return ver, page, secs, None
    ksz, kaddr, rsz, raddr, ssz, saddr, tags, page = struct.unpack_from('<IIIIIIII', b, 8)
    secs = [('kernel', ksz), ('ramdisk', rsz), ('second', ssz)]
    if ver >= 1: secs.append(('recovery_dtbo', struct.unpack_from('<I', b, 1632)[0]))
    if ver >= 2: secs.append(('dtb', struct.unpack_from('<I', b, 1648)[0]))
    return ver, page, secs, dict(kaddr=kaddr, raddr=raddr)

def main():
    a = [x for x in sys.argv[1:] if not x.startswith('--')]
    delay = 3000; flags = 0
    if '--no-fb' in sys.argv: flags |= 1
    if '--no-regs' in sys.argv: flags |= 2      # skip the display register reads
    if '--trigger' in sys.argv: flags |= 4      # unmask DECON HW trigger during the hold
    if '--abgr' in sys.argv: flags |= 8         # draw bars as a8b8g8r8 instead of a8r8g8b8
    if '--keep-trigger' in sys.argv: flags |= 4 | 16   # mainline only: leave DECON unmasked at hand-over
    img = sys.argv[sys.argv.index('--image') + 1] if '--image' in sys.argv else None
    dtbf = sys.argv[sys.argv.index('--dtb') + 1] if '--dtb' in sys.argv else None
    if bool(img) != bool(dtbf): sys.exit('--image and --dtb go together (mainline mode)')
    if img: flags |= 32 | 4 | 16     # mainline: unmask DECON and keep it unmasked
    if '--delay-ms' in sys.argv: delay = int(sys.argv[sys.argv.index('--delay-ms') + 1]); a = [x for x in a if x != str(delay)]
    a = [x for x in a if x not in (img, dtbf)]
    src, dst = a[0], a[1]
    b = bytearray(open(src, 'rb').read())
    ver, page, secs, addrs = parse(b)

    # slice the sections out of the stock image
    off = page; blobs = []
    for name, sz in secs:
        blobs.append((name, bytes(b[off:off + sz]))); off += up(sz, page)
    tail = bytes(b[off:])                       # SEANDROIDENFORCE tag / padding etc.
    kernel = blobs[0][1]
    dtb = None
    if img:
        kernel = open(img, 'rb').read(); dtb = open(dtbf, 'rb').read()
        if dtb[:4] != b'\xd0\x0d\xfe\xed': sys.exit('--dtb is not a flattened device tree')
        if len(dtb) > 0x200000: sys.exit('dtb larger than 2 MiB')
    if kernel[0x38:0x3c] != b'ARM\x64':
        sys.exit('stock kernel has no arm64 Image magic (gzip / appended dtb?): stub cannot hand over to it as-is')

    stub = bytearray(open(os.path.join(HERE, 'stub.bin'), 'rb').read())
    struct.pack_into('<QII', stub, 0x40, PAYLOAD_OFF, delay, flags)
    if len(stub) > PAYLOAD_OFF: sys.exit('stub larger than payload offset')
    if img:
        doff = PAYLOAD_OFF + up(len(kernel), 4096)
        struct.pack_into('<QIIQ', stub, 0x50, PAYLOAD_OFF, len(kernel), len(dtb), doff)
        newk = bytes(stub).ljust(PAYLOAD_OFF, b'\0') + kernel.ljust(up(len(kernel), 4096), b'\0') + dtb
    else:
        newk = bytes(stub).ljust(PAYLOAD_OFF, b'\0') + kernel

    if addrs:                                    # v0-v2: make sure we do not run into the ramdisk
        end = addrs['kaddr'] + len(newk)
        print('kernel_addr 0x%x  new end 0x%x  ramdisk_addr 0x%x' % (addrs['kaddr'], end, addrs['raddr']))
        if end + 0x400000 > addrs['raddr'] > addrs['kaddr']:
            sys.exit('kernel + stub + ~4 MiB bss would overlap the ramdisk load address')

    blobs[0] = ('kernel', newk)
    out = bytearray(b[:page])
    struct.pack_into('<I', out, 8, len(newk))
    for name, data in blobs:
        out += data.ljust(up(len(data), page), b'\0')
    if ver <= 2:                                 # id field: mkbootimg-style SHA1 over the sections
        h = hashlib.sha1()
        for name, data in blobs:
            h.update(data); h.update(struct.pack('<I', len(data)))
        struct.pack_into('32s', out, 576, h.digest())
    delta = len(out) - off                       # how far everything after the last section moved
    tail = bytearray(tail)
    if delta and tail[-64:-60] == b'AVBf':       # AVB footer: keep it at the partition end, fix its offsets
        pad = len(tail) - 64
        if delta > 0:                            # grew: eat zero padding in front of the footer
            i = pad
            while i > 0 and tail[i - 1] == 0 and pad - i < delta: i -= 1
            if pad - i < delta: sys.exit('not enough zero padding before the AVB footer to absorb the growth')
            del tail[i:i + delta]
        else:                                    # shrank (small mainline Image): add zeros so the footer stays at the partition end
            tail[pad:pad] = b'\0' * (-delta)
        f = len(tail) - 64
        maj, mnr, orig, vboff, vbsz = struct.unpack_from('>IIQQQ', tail, f + 4)
        struct.pack_into('>QQ', tail, f + 12, orig + delta, vboff + delta)
        print('AVB footer: original_image_size %d -> %d, vbmeta_offset %d -> %d (hash descriptor is now stale)' % (orig, orig + delta, vboff, vboff + delta))
    out += tail
    if len(out) != len(b): print('WARNING: output size %d != stock %d' % (len(out), len(b)))
    open(dst, 'wb').write(out)
    print('wrote %s: %d bytes (stock %d), kernel section %d -> %d, hdr v%d, page %d, tail %d bytes' %
          (dst, len(out), len(b), len(kernel), len(newk), ver, page, len(tail)))

main()
