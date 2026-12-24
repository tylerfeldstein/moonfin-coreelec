// SPDX-License-Identifier: GPL-2.0-or-later
//
// A big-endian bit reader with Exp-Golomb codes, for the SPS and RPU
// parsers. Reading past the end sets ok() to false and returns zeros.
#pragma once

#include <cstddef>
#include <cstdint>

namespace maml {

class BitReader {
 public:
  BitReader(const uint8_t *data, size_t size) : d_(data), n_(size * 8) {}

  bool ok() const { return ok_; }
  size_t pos() const { return pos_; }
  size_t left() const { return pos_ < n_ ? n_ - pos_ : 0; }

  bool bit()
  {
    if (pos_ >= n_) {
      ok_ = false;
      return false;
    }
    bool b = (d_[pos_ >> 3] >> (7 - (pos_ & 7))) & 1;
    pos_++;
    return b;
  }

  // Up to 64 bits.
  uint64_t bits(int count)
  {
    uint64_t v = 0;
    for (int i = 0; i < count; i++)
      v = (v << 1) | (bit() ? 1 : 0);
    return v;
  }

  void skip(size_t count)
  {
    pos_ += count;
    if (pos_ > n_) {
      pos_ = n_;
      ok_ = false;
    }
  }

  uint64_t ue()
  {
    int zeros = 0;
    while (!bit()) {
      if (!ok_ || ++zeros > 63) {
        ok_ = false;
        return 0;
      }
    }
    if (zeros == 0)
      return 0;
    return ((1ull << zeros) - 1) + bits(zeros);
  }

  int64_t se()
  {
    uint64_t k = ue();
    if (k & 1)
      return static_cast<int64_t>((k + 1) / 2);
    return -static_cast<int64_t>(k / 2);
  }

 private:
  const uint8_t *d_;
  size_t n_;
  size_t pos_ = 0;
  bool ok_ = true;
};

}  // namespace maml
