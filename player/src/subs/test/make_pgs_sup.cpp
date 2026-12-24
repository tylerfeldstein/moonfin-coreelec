// SPDX-License-Identifier: GPL-2.0-or-later
//
// Writes the PGS fixture track (pgs_writer.h, fixture_track) as a
// .sup file: make_pgs_sup <out.sup> [canvas_w canvas_h]. FFmpeg has no PGS
// encoder, so this is the source of every bitmap fixture; the DVB and DVD
// fixtures are transcoded from it by make_sub_fixtures.sh.
#include <cstdio>
#include <cstdlib>

#include "pgs_writer.h"

int main(int argc, char **argv)
{
  if (argc < 2) {
    fprintf(stderr, "usage: make_pgs_sup <out.sup> [canvas_w canvas_h]\n");
    return 2;
  }
  int w = argc > 3 ? atoi(argv[2]) : 1920;
  int h = argc > 3 ? atoi(argv[3]) : 1080;
  FILE *f = fopen(argv[1], "wb");
  if (!f) {
    perror(argv[1]);
    return 1;
  }
  for (const pgs::TimedSet &t : pgs::fixture_track(w, h)) {
    pgs::Bytes b = pgs::to_sup(t.set, t.ms * 90);
    fwrite(b.data(), 1, b.size(), f);
  }
  fclose(f);
  return 0;
}
