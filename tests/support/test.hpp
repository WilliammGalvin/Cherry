#pragma once

#include <cstdio>
#include <string_view>

namespace cherry_test {

struct counter {
  int failures{0};
  int checks{0};
};

inline counter *active = nullptr;

inline void check(bool cond, std::string_view expr, const char *file, int line,
                  std::string_view detail = {}) {
  if (active != nullptr)
    ++active->checks;
  if (cond)
    return;
  if (active != nullptr)
    ++active->failures;
  std::fprintf(stderr, "FAIL %s:%d: %.*s", file, line,
               static_cast<int>(expr.size()), expr.data());
  if (!detail.empty())
    std::fprintf(stderr, " -- %.*s", static_cast<int>(detail.size()),
                 detail.data());
  std::fprintf(stderr, "\n");
}

inline int report(const char *name) {
  counter *seen = active;
  active = nullptr;
  if (seen == nullptr)
    return 0;
  if (seen->failures == 0) {
    std::printf("ok %s (%d checks)\n", name, seen->checks);
    return 0;
  }
  std::printf("FAILED %s (%d failures / %d checks)\n", name, seen->failures,
              seen->checks);
  return 1;
}

} // namespace cherry_test

#define CHERRY_CHECK(cond)                                                     \
  cherry_test::check((cond), #cond, __FILE__, __LINE__)

#define CHERRY_CHECK_MSG(cond, msg)                                            \
  cherry_test::check((cond), #cond, __FILE__, __LINE__, (msg))
