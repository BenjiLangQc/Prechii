// SPDX-FileCopyrightText: Copyright 2026 Prechii contributors
// SPDX-License-Identifier: GPL-3.0-or-later

// AMD FSR frame generation through AMD's frame generation swapchain for Vulkan, ported from the
// draft by JuliusBairaktaris in zortos293/Lichii#831. AMD's runtime offers FSR Frame Generation
// 3.1 on any GPU and the 4.x ML model on RDNA 4; it is loaded from the user folder's
// "fidelityfx" folder (ffx_files.h), never shipped.

#pragma once

#include <optional>
#include <string>

#include "common/common_types.h"

namespace Vulkan {

class Device;

class AmdFrameGen {
public:
    struct Provider {
        u64 id{};
        std::string name;
    };
    struct Providers {
        Provider frame_generation;
        Provider swapchain;
    };

    /// "AMD FSR Frame Generation" is the chosen frame generation, and frame generation is on.
    [[nodiscard]] static bool Wanted();

    /// The newest frame generation and swapchain AMD's runtime offers for this device, after
    /// logging every version it offers. None without the runtime files or an offer.
    [[nodiscard]] static std::optional<Providers> FindProviders(const Device& device);
};

} // namespace Vulkan
