"""Put another kernel in the box's kernel.img, or a line in its cfgload.

  bootimg.py STOCK_KERNEL_IMG NEW_IMAGE_LZO OUT      keeps the ramdisk and header, recomputes the id
  bootimg.py --cfgload STOCK_CFGLOAD OUT             adds the one-shot boot of /flash/kernel.stock

Both first rebuild the stock file from its parts and stop unless it comes out
byte for byte the same.
"""
import hashlib
import struct
import sys
import zlib

LOAD = b'fatload ${device} ${devnr}:${partnr} ${loadaddr} kernel.img\n'
STOCK = (b'if test "${reboot_mode}" = "charging"; then '
         b'fatload ${device} ${devnr}:${partnr} ${loadaddr} kernel.stock; fi\n')


def unpack(d):
    ks, _, rs = struct.unpack('<III', d[8:20])
    pg = struct.unpack('<I', d[36:40])[0]
    ro = pg + (ks + pg - 1) // pg * pg
    return pg, d[pg:pg + ks], d[ro:ro + rs]


def repack(d, kernel):
    pg, _, ramdisk = unpack(d)
    h = bytearray(d[:pg])
    h[8:12] = struct.pack('<I', len(kernel))
    s = hashlib.sha1()
    for b in (kernel, ramdisk, b''):
        s.update(b)
        s.update(struct.pack('<I', len(b)))
    h[576:596] = s.digest()
    pad = lambda b: b + b'\0' * (-len(b) % pg)
    return bytes(h) + pad(kernel) + pad(ramdisk)


def script(d, text):
    body = struct.pack('>II', len(text), 0) + text
    h = bytearray(d[:64])
    h[12:16] = struct.pack('>I', len(body))
    h[24:28] = struct.pack('>I', zlib.crc32(body))
    h[4:8] = b'\0' * 4
    h[4:8] = struct.pack('>I', zlib.crc32(bytes(h)))
    return bytes(h) + body


def main(a):
    if len(a) == 3 and a[0] == '--cfgload':
        d = open(a[1], 'rb').read()
        text = d[72:]
        if script(d, text) != d or text.count(LOAD) != 1 or STOCK in text:
            raise SystemExit('cfgload is not the stock one this knows')
        out = script(d, text.replace(LOAD, LOAD + STOCK))
    elif len(a) == 3:
        d = open(a[0], 'rb').read()
        if repack(d, unpack(d)[1]) != d:
            raise SystemExit('kernel.img does not rebuild to itself')
        out = repack(d, open(a[1], 'rb').read())
    else:
        raise SystemExit(__doc__)
    open(a[2], 'wb').write(out)


main(sys.argv[1:])
