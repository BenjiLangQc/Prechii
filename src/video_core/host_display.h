// SPDX-FileCopyrightText: Copyright 2026 Prechii contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>

#include "common/common_types.h"

namespace Tegra {

// Refresh rate of the display the game window is on, in Hz; 0 when the frontend hasn't said.
inline std::atomic<u32> g_nx2_display_refresh_hz{0};

} // namespace Tegra
