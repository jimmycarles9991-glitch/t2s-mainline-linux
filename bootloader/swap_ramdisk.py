#!/usr/bin/env python3
"""swap_ramdisk.py BOOT.img OUT.img [--ramdisk FILE] [--kernel FILE]

Replaces the ramdisk and/or kernel section of an Android boot image (header
v0-v4), keeping everything else (cmdline, dtb, second, trailing data). Sizes
in the header are updated; for v0-v2 the SHA1 id is recomputed mkbootimg
style. The AVB footer at the end of the partition is kept at the partition
end with its offsets fixed, like bootloader/pack.py does.

Nothing is flashed by this script.
"""
import hashlib, struct, sys

def parse(b):
    if b[:8] != b'ANDROID!':
        sys.exit('not an Android boot image')
    ver = struct.unpack_from('<I', b, 40)[0]
    if ver >= 3:
        ksz, rsz = struct.unpack_from('<II', b, 8)
        bs_sz = struct.unpack_from('<I', b, 1580)[0] if ver >= 4 else 0
        return dict(ksz=ksz, rsz=rsz, ssz=0, rdtbo_sz=0, dtb_sz=0,
                    bs_sz=bs_sz, page=4096, ver=ver)
    ksz, kaddr, rsz, raddr, ssz, saddr, tags, page = struct.unpack_from('<IIIIIIII', b, 8)
    rdtbo_sz = struct.unpack_from('<I', b, 1632)[0] if ver >= 1 else 0
    dtb_sz = struct.unpack_from('<I', b, 1648)[0] if ver >= 2 else 0
    return dict(ksz=ksz, rsz=rsz, ssz=ssz, rdtbo_sz=rdtbo_sz, dtb_sz=dtb_sz,
                bs_sz=0, page=page, ver=ver)

def order(h):
    if h['ver'] >= 3:
        return ('kernel', 'ramdisk', 'bootsig') if h['ver'] >= 4 else ('kernel', 'ramdisk')
    return ('kernel', 'ramdisk', 'second', 'recovery_dtbo', 'dtb')

def size_of(h, name):
    return {'kernel': h['ksz'], 'ramdisk': h['rsz'], 'second': h['ssz'],
            'recovery_dtbo': h['rdtbo_sz'], 'dtb': h['dtb_sz'],
            'bootsig': h['bs_sz']}[name]

def sections(b, h):
    page = h['page']
    off = page
    out = {}
    for name in order(h):
        sz = size_of(h, name)
        out[name] = b[off:off+sz]
        off += (sz + page - 1) // page * page
    out['_tail_off'] = off
    out['_tail'] = b[off:]
    return out

def build(b, h, secs, kernel=None, ramdisk=None):
    page = h['page']
    hdr = bytearray(b[:page])
    if kernel is not None:
        struct.pack_into('<I', hdr, 8, len(kernel))
    if ramdisk is not None:
        struct.pack_into('<I', hdr, 12 if h['ver'] >= 3 else 16, len(ramdisk))
    if h['ver'] < 3:
        sha = hashlib.sha1()
        for name in order(h):
            data = kernel if name == 'kernel' and kernel is not None else \
                   ramdisk if name == 'ramdisk' and ramdisk is not None else secs[name]
            if data:
                sha.update(data)
        hdr[576:584] = sha.digest()
    pad = lambda x: x + b'\0' * ((page - len(x) % page) % page)
    out = bytearray(hdr)
    for name in order(h):
        data = kernel if name == 'kernel' and kernel is not None else \
               ramdisk if name == 'ramdisk' and ramdisk is not None else secs[name]
        if data:
            out += pad(data)
    delta = len(out) - secs['_tail_off']
    tail = bytearray(secs['_tail'])
    if delta and tail[-64:-60] == b'AVBf':          # keep the footer at the partition end
        pad0 = len(tail) - 64
        if delta > 0:                              # grew: eat zero padding in front of the footer
            i = pad0
            while i > 0 and tail[i-1] == 0 and pad0 - i < delta:
                i -= 1
            if pad0 - i < delta:
                sys.exit('not enough zero padding before the AVB footer to absorb the growth')
            del tail[i:i+delta]
        else:                                      # shrank: add zeros
            tail[pad0:pad0] = b'\0' * (-delta)
        f = len(tail) - 64
        maj, mnr, orig, vboff, vbsz = struct.unpack_from('>IIQQQ', tail, f + 4)
        struct.pack_into('>QQ', tail, f + 12, orig + delta, vboff + delta)
        print('AVB footer adjusted: original_image_size %d -> %d (hash descriptor now stale)' % (orig, orig + delta))
    out += tail
    if len(out) != len(b):
        print('WARNING: output size %d != input %d' % (len(out), len(b)))
    return bytes(out)

def main():
    args = sys.argv[1:]
    kernel = ramdisk = None
    if '--kernel' in args:
        i = args.index('--kernel'); kernel = open(args[i+1], 'rb').read(); del args[i:i+2]
    if '--ramdisk' in args:
        i = args.index('--ramdisk'); ramdisk = open(args[i+1], 'rb').read(); del args[i:i+2]
    if len(args) != 2:
        sys.exit(__doc__)
    b = open(args[0], 'rb').read()
    h = parse(b)
    secs = sections(b, h)
    out = build(b, h, secs, kernel, ramdisk)
    open(args[1], 'wb').write(out)
    print("header v%d page %d: kernel %d%s ramdisk %d%s out %d bytes (in %d)" %
          (h['ver'], h['page'], h['ksz'],
           (" -> %d" % len(kernel)) if kernel is not None else "",
           h['rsz'], (" -> %d" % len(ramdisk)) if ramdisk is not None else "",
           len(out), len(b)))

if __name__ == '__main__':
    main()
