// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "crt.hpp"

namespace space_ref {
// The pre-speed-up filter (commit 00006be), kept for comparison tests and benchmarks.
void crt_apply_reference(std::uint8_t *data, int stride, int width, int height, space::DisplayMode mode, int frame, bool flicker = true);
}  // namespace space_ref
