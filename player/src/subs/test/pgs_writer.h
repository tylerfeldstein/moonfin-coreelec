// SPDX-License-Identifier: GPL-2.0-or-later
//
// Builds PGS (HDMV presentation graphics) display sets for the tests
// and fixtures: segments as Matroska stores them (type, 16-bit size,
// payload, no "PG" header), and the .sup form (each segment behind "PG",
// PTS and DTS at 90 kHz). Layout from the HDMV PG stream format as FFmpeg's
// pgssubdec.c reads it.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace pgs {

using Bytes = std::vector<uint8_t>;

struct PaletteEntry {
  uint8_t index, y, cr, cb, alpha;
};

struct Object {
  int id = 0;
  int x = 0, y = 0, width = 0, height = 0;
  bool forced = false;
  // Pixels as palette indexes, width * height, row by row.
  std::vector<uint8_t> pixels;
};

inline void be16(Bytes &b, int v)
{
  b.push_back(static_cast<uint8_t>(v >> 8));
  b.push_back(static_cast<uint8_t>(v));
}

inline void segment(Bytes &out, uint8_t type, const Bytes &payload)
{
  out.push_back(type);
  be16(out, static_cast<int>(payload.size()));
  out.insert(out.end(), payload.begin(), payload.end());
}

// HDMV run-length coding, as pgssubdec.c decodes it: a non-zero byte is
// one pixel of that colour; 0x00 then a flags byte: 0 ends the line, else
// bits 0-5 (and with 0x40 the next byte) are the run length, and with 0x80
// the colour follows (else colour 0).
inline Bytes rle(const Object &o)
{
  Bytes r;
  for (int y = 0; y < o.height; y++) {
    const uint8_t *row = o.pixels.data() + static_cast<size_t>(y) * o.width;
    int x = 0;
    while (x < o.width) {
      uint8_t c = row[x];
      int n = 1;
      while (x + n < o.width && row[x + n] == c && n < 16383)
        n++;
      if (c != 0 && n <= 2) {
        for (int k = 0; k < n; k++)
          r.push_back(c);
      } else {
        r.push_back(0);
        uint8_t flags = static_cast<uint8_t>((c ? 0x80 : 0) | (n > 63 ? 0x40 : 0));
        if (n > 63) {
          r.push_back(static_cast<uint8_t>(flags | (n >> 8)));
          r.push_back(static_cast<uint8_t>(n & 0xFF));
        } else {
          r.push_back(static_cast<uint8_t>(flags | n));
        }
        if (c)
          r.push_back(c);
      }
      x += n;
    }
    r.push_back(0);
    r.push_back(0);
  }
  return r;
}

// One display set that shows objects (epoch start), or with no objects one
// that clears the screen. composition is the composition number.
inline Bytes display_set(int canvas_w, int canvas_h, int composition, const std::vector<PaletteEntry> &palette,
                         const std::vector<Object> &objects)
{
  Bytes out, p;
  // Presentation composition segment.
  be16(p, canvas_w);
  be16(p, canvas_h);
  p.push_back(0x10);  // frame rate code (ignored by decoders)
  be16(p, composition);
  p.push_back(objects.empty() ? 0x00 : 0x80);  // normal (clear) / epoch start
  p.push_back(0x00);                            // palette update flag
  p.push_back(0x00);                            // palette id
  p.push_back(static_cast<uint8_t>(objects.size()));
  for (size_t i = 0; i < objects.size(); i++) {
    const Object &o = objects[i];
    be16(p, o.id);
    p.push_back(static_cast<uint8_t>(i));  // window id
    p.push_back(o.forced ? 0x40 : 0x00);   // cropped 0x80, forced 0x40
    be16(p, o.x);
    be16(p, o.y);
  }
  segment(out, 0x16, p);
  // Window definition segment: one window per object.
  p.clear();
  p.push_back(static_cast<uint8_t>(objects.size()));
  for (size_t i = 0; i < objects.size(); i++) {
    const Object &o = objects[i];
    p.push_back(static_cast<uint8_t>(i));
    be16(p, o.x);
    be16(p, o.y);
    be16(p, o.width);
    be16(p, o.height);
  }
  segment(out, 0x17, p);
  if (!objects.empty()) {
    // Palette definition segment.
    p.clear();
    p.push_back(0x00);  // palette id
    p.push_back(0x00);  // version
    for (const PaletteEntry &e : palette) {
      p.push_back(e.index);
      p.push_back(e.y);
      p.push_back(e.cr);
      p.push_back(e.cb);
      p.push_back(e.alpha);
    }
    segment(out, 0x14, p);
    // Object definition segments, each complete in one segment.
    for (const Object &o : objects) {
      Bytes data = rle(o);
      p.clear();
      be16(p, o.id);
      p.push_back(0x00);  // version
      p.push_back(0xC0);  // first and last in sequence
      size_t len = data.size() + 4;
      p.push_back(static_cast<uint8_t>(len >> 16));
      p.push_back(static_cast<uint8_t>(len >> 8));
      p.push_back(static_cast<uint8_t>(len));
      be16(p, o.width);
      be16(p, o.height);
      p.insert(p.end(), data.begin(), data.end());
      segment(out, 0x15, p);
    }
  }
  segment(out, 0x80, {});
  return out;
}

// The .sup form of a display set: every segment behind "PG", PTS, DTS.
inline Bytes to_sup(const Bytes &set, int64_t pts_90k)
{
  Bytes out;
  size_t i = 0;
  while (i + 3 <= set.size()) {
    size_t len = 3 + ((static_cast<size_t>(set[i + 1]) << 8) | set[i + 2]);
    out.push_back('P');
    out.push_back('G');
    for (int k = 3; k >= 0; k--)
      out.push_back(static_cast<uint8_t>(pts_90k >> (8 * k)));
    for (int k = 0; k < 4; k++)
      out.push_back(0);  // DTS 0, as most .sup writers do
    out.insert(out.end(), set.begin() + static_cast<long>(i), set.begin() + static_cast<long>(i + len));
    i += len;
  }
  return out;
}

// A filled rectangle with a one-pixel border of another colour and a
// transparent (index 0) corner pixel, so a test can find every colour.
inline Object box(int id, int x, int y, int w, int h, uint8_t fill, uint8_t border, bool forced)
{
  Object o;
  o.id = id;
  o.x = x;
  o.y = y;
  o.width = w;
  o.height = h;
  o.forced = forced;
  o.pixels.assign(static_cast<size_t>(w) * h, fill);
  for (int yy = 0; yy < h; yy++)
    for (int xx = 0; xx < w; xx++)
      if (yy == 0 || xx == 0 || yy == h - 1 || xx == w - 1)
        o.pixels[static_cast<size_t>(yy) * w + xx] = border;
  o.pixels[0] = 0;
  return o;
}

// The palette every fixture uses. Index 0 transparent, 1 white (BT.709
// limited range Y 235), 2 black outline, 3 red, 4 green at alpha 128.
inline std::vector<PaletteEntry> fixture_palette()
{
  return {
      {0, 16, 128, 128, 0},
      {1, 235, 128, 128, 255},
      {2, 16, 128, 128, 255},
      {3, 63, 240, 102, 255},
      {4, 173, 42, 26, 128},
  };
}

// The schedule of the fixture track (also used by make_sub_fixtures):
//   1000 ms: two objects, a forced white box with a black border
//            (200x40 at 100,900) and a red box (100x20 at 1500,100)
//   2000 ms: clear
//   3000 ms: one green box at alpha 128 (300x50 at 800,950)
//   4500 ms: clear
struct TimedSet {
  int64_t ms;
  Bytes set;
};
inline std::vector<TimedSet> fixture_track(int canvas_w = 1920, int canvas_h = 1080)
{
  auto pal = fixture_palette();
  std::vector<TimedSet> t;
  t.push_back({1000, display_set(canvas_w, canvas_h, 1, pal,
                                 {box(0, 100, 900, 200, 40, 1, 2, true), box(1, 1500, 100, 100, 20, 3, 3, false)})});
  t.push_back({2000, display_set(canvas_w, canvas_h, 2, pal, {})});
  t.push_back({3000, display_set(canvas_w, canvas_h, 3, pal, {box(0, 800, 950, 300, 50, 4, 4, false)})});
  t.push_back({4500, display_set(canvas_w, canvas_h, 4, pal, {})});
  return t;
}

}  // namespace pgs
