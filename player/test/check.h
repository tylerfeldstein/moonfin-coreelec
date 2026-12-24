// SPDX-License-Identifier: GPL-2.0-or-later
//
// A minimal test harness (the build container has no test framework for the
// box sysroot). TEST(name) { ... } registers a test; CHECK* record failures
// and keep going; main() runs every test and returns 1 when any failed.
#pragma once

#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace check {

struct Test {
  const char *name;
  std::function<void()> fn;
};

inline std::vector<Test> &registry()
{
  static std::vector<Test> r;
  return r;
}

inline int &failures()
{
  static int f = 0;
  return f;
}

struct Register {
  Register(const char *name, std::function<void()> fn) { registry().push_back({name, std::move(fn)}); }
};

inline void fail(const char *file, int line, const std::string &what)
{
  failures()++;
  fprintf(stderr, "FAIL %s:%d: %s\n", file, line, what.c_str());
}

template <typename A, typename B>
std::string describe(const A &a, const B &b)
{
  return std::to_string(a) + " vs " + std::to_string(b);
}
inline std::string describe(const std::string &a, const std::string &b)
{
  return "\"" + a + "\" vs \"" + b + "\"";
}
inline std::string describe(const char *a, const std::string &b)
{
  return describe(std::string(a), b);
}
inline std::string describe(const std::string &a, const char *b)
{
  return describe(a, std::string(b));
}
inline std::string describe(const char *a, const char *b)
{
  return describe(std::string(a), std::string(b));
}

inline int run_all(int argc, char **argv)
{
  int ran = 0;
  for (const Test &t : registry()) {
    if (argc > 1 && strstr(t.name, argv[1]) == nullptr)
      continue;
    int before = failures();
    fprintf(stderr, "RUN  %s\n", t.name);
    t.fn();
    fprintf(stderr, "%s %s\n", failures() == before ? "OK  " : "FAILED", t.name);
    ran++;
  }
  fprintf(stderr, "%d tests, %d failed checks\n", ran, failures());
  return failures() ? 1 : 0;
}

}  // namespace check

#define CHECK_CAT2(a, b) a##b
#define CHECK_CAT(a, b) CHECK_CAT2(a, b)
#define TEST(name)                                                              \
  static void name();                                                           \
  static check::Register CHECK_CAT(reg_, name)(#name, name);                    \
  static void name()

#define CHECK(cond)                                    \
  do {                                                 \
    if (!(cond))                                       \
      check::fail(__FILE__, __LINE__, "CHECK(" #cond ")"); \
  } while (0)

#define CHECK_EQ(a, b)                                                                       \
  do {                                                                                       \
    auto check_a_ = (a);                                                                     \
    auto check_b_ = (b);                                                                     \
    if (!(check_a_ == check_b_))                                                             \
      check::fail(__FILE__, __LINE__, "CHECK_EQ(" #a ", " #b "): " + check::describe(check_a_, check_b_)); \
  } while (0)

#define CHECK_MAIN() \
  int main(int argc, char **argv) { return check::run_all(argc, argv); }
