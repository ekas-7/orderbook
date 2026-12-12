// A tiny test harness: TEST(name) registers a function, CHECK / CHECK_EQ
// record failures, MINITEST_MAIN() runs everything. Exit code 0 means pass.
#pragma once

#include <cstdio>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace minitest {

struct Case {
  const char* name;
  void (*fn)();
};
inline std::vector<Case>& registry() {
  static std::vector<Case> r;
  return r;
}
inline int& failures() {
  static int f = 0;
  return f;
}
struct Registrar {
  Registrar(const char* n, void (*f)()) { registry().push_back({n, f}); }
};

inline void fail(const char* file, int line, const std::string& msg) {
  std::fprintf(stderr, "  FAIL %s:%d: %s\n", file, line, msg.c_str());
  ++failures();
}

template <class A, class B>
void check_eq(const A& a, const B& b, const char* ea, const char* eb, const char* file, int line) {
  if (!(a == b)) {
    std::ostringstream os;
    os << ea << " == " << eb << "  (" << +a << " vs " << +b << ")";
    fail(file, line, os.str());
  }
}

inline int run_all() {
  for (const auto& c : registry()) {
    const int before = failures();
    std::printf("[ RUN  ] %s\n", c.name);
    std::fflush(stdout);
    c.fn();
    std::printf("[ %s ] %s\n", failures() == before ? " OK " : "FAIL", c.name);
  }
  std::printf("%zu test(s), %d failure(s)\n", registry().size(), failures());
  return failures() == 0 ? 0 : 1;
}

}  // namespace minitest

#define TEST(name)                                                      \
  static void name();                                                   \
  static minitest::Registrar registrar_##name(#name, &name);            \
  static void name()

#define CHECK(cond) \
  do { if (!(cond)) minitest::fail(__FILE__, __LINE__, #cond); } while (0)
#define CHECK_EQ(a, b) minitest::check_eq((a), (b), #a, #b, __FILE__, __LINE__)
// Aborts the current test function on failure (for loops where continuing is noise).
#define REQUIRE(cond) \
  do { if (!(cond)) { minitest::fail(__FILE__, __LINE__, #cond); return; } } while (0)

#define MINITEST_MAIN() int main() { return minitest::run_all(); }
