// SPDX-License-Identifier: GPL-2.0-or-later
//
// Writes the test sample (sample_mkv.h) to the path given.
#include <cstdio>

#include "sample_mkv.h"

int main(int argc, char **argv)
{
  if (argc != 2) {
    fprintf(stderr, "usage: make_sample OUT.mkv\n");
    return 2;
  }
  return sample::write(argv[1]) ? 0 : 1;
}
