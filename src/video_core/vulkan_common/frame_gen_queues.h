// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// Ported from JuliusBairaktaris's draft in zortos293/Lichii#831 (6618222a09), starting from the
// queues the renderer and Streamline already take.

#pragma once

#include <algorithm>
#include <optional>
#include <span>
#include <vector>

#include <vulkan/vulkan_core.h>

#include "common/common_types.h"

namespace Vulkan {

/// What the planner needs to know of a queue family.
struct QueueFamilyTraits {
    VkQueueFlags flags{};
    u32 count{};
    bool present{}; ///< Can present to the window's surface.
};

struct QueueSlot {
    u32 family{};
    u32 index{};
};

/// The queues AMD's frame generation swapchain takes besides the game's (graphics) queue
/// (ffxCreateContextDescFrameGenerationSwapChainVK): present (graphics + compute + present
/// first, else transfer + present), async compute (a compute-only family first) and image
/// acquire (a family without graphics, compute or transfer first, then any without graphics),
/// in the order of AMD's Cauldron sample (device_vk.cpp GetQueues).
struct FrameGenQueuePlan {
    QueueSlot present;
    QueueSlot async_compute;
    QueueSlot image_acquire;
    /// Queues to create per family (index = family), those already taken included.
    std::vector<u32> counts;
};

/// `taken`: the queues per family the device already creates (the renderer's and Streamline's).
[[nodiscard]] inline std::optional<FrameGenQueuePlan> PlanFrameGenQueues(
    std::span<const QueueFamilyTraits> families, std::span<const u32> taken) {
    if (taken.size() != families.size()) {
        return std::nullopt;
    }
    std::vector<u32> used(taken.begin(), taken.end());
    const auto has = [&](u32 family, VkQueueFlags flags) {
        return (families[family].flags & flags) == flags;
    };
    const auto take = [&](auto&& accept) -> std::optional<QueueSlot> {
        for (u32 family = 0; family < families.size(); ++family) {
            if (used[family] < families[family].count && accept(family)) {
                return QueueSlot{family, used[family]++};
            }
        }
        return std::nullopt;
    };
    constexpr VkQueueFlags GRAPHICS_COMPUTE = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
    auto present = take([&](u32 f) { return has(f, GRAPHICS_COMPUTE) && families[f].present; });
    if (!present) {
        present = take([&](u32 f) { return has(f, VK_QUEUE_TRANSFER_BIT) && families[f].present; });
    }
    auto acquire = take([&](u32 f) {
        return (families[f].flags &
                (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT)) == 0;
    });
    if (!acquire) {
        acquire = take([&](u32 f) { return (families[f].flags & VK_QUEUE_GRAPHICS_BIT) == 0; });
    }
    auto compute = take([&](u32 f) {
        return has(f, VK_QUEUE_COMPUTE_BIT) && (families[f].flags & VK_QUEUE_GRAPHICS_BIT) == 0;
    });
    if (!compute) {
        compute = take([&](u32 f) { return has(f, VK_QUEUE_COMPUTE_BIT); });
    }
    if (!present || !acquire || !compute) {
        return std::nullopt;
    }
    return FrameGenQueuePlan{
        .present = *present,
        .async_compute = *compute,
        .image_acquire = *acquire,
        .counts = used,
    };
}

} // namespace Vulkan
