// Minimal self-contained test harness (no external dependencies).
#pragma once

#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace testfw {

struct TestCase {
  const char* name;
  std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
  static std::vector<TestCase> r;
  return r;
}

inline int& failures() {
  static int f = 0;
  return f;
}

inline int runAll(const char* suite) {
  for (const TestCase& t : registry()) {
    int before = failures();
    t.fn();
    bool ok = failures() == before;
    std::printf("[%s] %s %s\n", suite, ok ? "PASS" : "FAIL", t.name);
  }
  std::printf("[%s] %zu tests, %d failed assertions\n", suite, registry().size(), failures());
  return failures() == 0 ? 0 : 1;
}

} // namespace testfw

#define TEST(name)                                                              \
  static void test_##name();                                                    \
  static const bool reg_##name = (testfw::registry().push_back(                 \
                                      {#name, test_##name}),                    \
                                  true);                                        \
  static void test_##name()

#define EXPECT(cond)                                                            \
  do {                                                                          \
    if (!(cond)) {                                                              \
      std::printf("  assertion failed: %s (%s:%d)\n", #cond, __FILE__, __LINE__);\
      ++testfw::failures();                                                     \
    }                                                                           \
  } while (0)

#define EXPECT_EQ(a, b)                                                         \
  do {                                                                          \
    auto va = (a);                                                              \
    auto vb = (b);                                                              \
    if (!(va == vb)) {                                                          \
      std::printf("  assertion failed: %s == %s (%s:%d)\n", #a, #b, __FILE__,   \
                  __LINE__);                                                    \
      ++testfw::failures();                                                     \
    }                                                                           \
  } while (0)

#define EXPECT_CONTAINS(hay, needle)                                            \
  do {                                                                          \
    if (std::string(hay).find(needle) == std::string::npos) {                   \
      std::printf("  expected '%s' in diagnostics (%s:%d)\n", needle, __FILE__, \
                  __LINE__);                                                    \
      ++testfw::failures();                                                     \
    }                                                                           \
  } while (0)

// Each test executable defines its own main() calling
// testfw::runAll(TEST_SUITE_NAME) after including this header.
