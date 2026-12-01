// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.
//
// Minimal test helpers: CHECK records a failure and keeps going.

#pragma once

#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace check {
inline int failures = 0;
inline int passes = 0;
inline std::vector<std::pair<const char *, std::function<void()>>> &cases()
{
    static std::vector<std::pair<const char *, std::function<void()>>> c;
    return c;
}
struct Reg {
    Reg(const char *n, std::function<void()> f) { cases().push_back({n, std::move(f)}); }
};
inline int run_all()
{
    for (auto &c : cases()) {
        const int before = failures;
        c.second();
        std::printf("%s %s\n", failures == before ? "ok  " : "FAIL", c.first);
    }
    std::printf("%zu cases, %d checks passed, %d failed\n", cases().size(), passes, failures);
    return failures == 0 ? 0 : 1;
}
}  // namespace check

#define CHECK_CAT2(a, b) a##b
#define CHECK_CAT(a, b) CHECK_CAT2(a, b)
#define TEST(name)                                                              \
    static void name();                                                         \
    static check::Reg CHECK_CAT(reg_, name)(#name, name);                       \
    static void name()
#define CHECK(cond)                                                                           \
    do {                                                                                      \
        if (cond) {                                                                           \
            ++check::passes;                                                                  \
        } else {                                                                              \
            ++check::failures;                                                                \
            std::printf("  %s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond);            \
        }                                                                                     \
    } while (0)
#define CHECK_NEAR(a, b, eps) CHECK(std::fabs(double(a) - double(b)) <= (eps))
#define TEST_MAIN() \
    int main() { return check::run_all(); }
