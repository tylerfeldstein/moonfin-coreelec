#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Turns a raw DTS core stream (ffmpeg -c:a dca -f dts) into a DTS-HD stream
# by appending an extension substream (EXSS) to every core frame:
#   ma   one asset in lossless coding mode (XLL): libavcodec's dca parser
#        reports profile DTS-HD MA
#   hra  one asset with an XBR extension: profile DTS-HD HRA
# The EXSS header is valid for FFmpeg's parser (dca_exss.c); its payload is
# filler, so a decoder plays the core only. Used for the IEC 61937 type IV
# (HBR) packing tests: the spdif muxer packs core + EXSS without decoding.
#
#   python3 -I make_dtshd.py ma|hra core.dts out.dts [payload_bytes]
import random
import sys


class Bits:
    def __init__(self):
        self.v = 0
        self.n = 0

    def put(self, value, bits):
        self.v = (self.v << bits) | (value & ((1 << bits) - 1))
        self.n += bits

    def pad_to(self, bits):
        assert self.n <= bits, (self.n, bits)
        self.put(0, bits - self.n)

    def bytes(self):
        assert self.n % 8 == 0
        return self.v.to_bytes(self.n // 8, "big")


def exss(kind, payload):
    asset = len(payload)
    b = Bits()
    b.put(0x64582025, 32)  # sync
    b.put(0, 8)            # user defined
    b.put(0, 2)            # extension substream index
    b.put(0, 1)            # short header sizes
    header = 16 if kind == "ma" else 17
    b.put(header - 1, 8)
    b.put(header + asset - 1, 16)  # EXSS size
    b.put(0, 1)            # no static fields: one presentation, one asset
    b.put(asset - 1, 16)   # asset size
    start = b.n
    if kind == "ma":
        b.put(5 - 1, 9)    # descriptor size, bytes
        b.put(0, 3)        # asset index
        b.put(0, 1)        # no DRC
        b.put(0, 1)        # no dialog normalization
        b.put(1, 2)        # coding mode 1: lossless (XLL)
        b.put(asset - 1, 16)  # XLL size
        b.put(0, 1)        # no XLL sync word
        b.put(0, 3)        # DTS-HD stream id
        b.pad_to(start + 5 * 8)
    else:
        b.put(6 - 1, 9)
        b.put(0, 3)
        b.put(0, 1)
        b.put(0, 1)
        b.put(0, 2)        # coding mode 0: components
        b.put(0x020, 12)   # extension mask: XBR
        b.put(asset - 1, 14)  # XBR size
        b.pad_to(start + 6 * 8)
    b.pad_to(header * 8)
    return b.bytes() + payload


def main():
    kind, src, dst = sys.argv[1], sys.argv[2], sys.argv[3]
    size = int(sys.argv[4]) if len(sys.argv) > 4 else (3000 if kind == "ma" else 1500)
    data = open(src, "rb").read()
    rnd = random.Random(7)
    out = bytearray()
    pos = 0
    frames = 0
    while pos + 9 <= len(data):
        if data[pos:pos + 4] != b"\x7f\xfe\x80\x01":
            raise SystemExit("no core sync at %d" % pos)
        core = ((int.from_bytes(data[pos + 5:pos + 8], "big") >> 4) & 0x3FFF) + 1
        out += data[pos:pos + core]
        payload = bytes(rnd.getrandbits(8) for _ in range(size))
        out += exss(kind, payload)
        pos += core
        frames += 1
    open(dst, "wb").write(out)
    print("%s: %d frames, core + %d byte EXSS each" % (dst, frames, size))


main()
