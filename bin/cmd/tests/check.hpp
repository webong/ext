// A tiny test harness: CHECK records a failure and carries on; the test's main
// returns non-zero if any check failed.
#pragma once

#include <cstdio>
#include <string>

inline int& check_failures() {
  static int n = 0;
  return n;
}

#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      ++check_failures();                                                    \
    }                                                                        \
  } while (0)

#define CHECK_EQ(a, b)                                                       \
  do {                                                                       \
    auto va_ = (a);                                                          \
    auto vb_ = (b);                                                          \
    if (!(va_ == vb_)) {                                                     \
      std::fprintf(stderr, "%s:%d: CHECK_EQ failed: %s != %s\n", __FILE__, __LINE__, #a, #b); \
      ++check_failures();                                                    \
    }                                                                        \
  } while (0)

#define CHECK_THROWS(stmt)                                                   \
  do {                                                                       \
    bool threw_ = false;                                                     \
    try {                                                                    \
      stmt;                                                                  \
    } catch (...) {                                                          \
      threw_ = true;                                                         \
    }                                                                        \
    if (!threw_) {                                                           \
      std::fprintf(stderr, "%s:%d: CHECK_THROWS failed: %s\n", __FILE__, __LINE__, #stmt); \
      ++check_failures();                                                    \
    }                                                                        \
  } while (0)

inline bool contains(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

inline int finish() {
  if (check_failures()) {
    std::fprintf(stderr, "%d check(s) failed\n", check_failures());
    return 1;
  }
  return 0;
}
