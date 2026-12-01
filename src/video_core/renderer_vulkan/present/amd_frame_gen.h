// SPDX-FileCopyrightText: Copyright 2026 Prechii contributors
// SPDX-License-Identifier: GPL-3.0-or-later

// AMD FSR frame generation through AMD's frame generation swapchain for Vulkan, ported from the
// draft by JuliusBairaktaris in zortos293/Lichii#831. AMD's runtime offers FSR Frame Generation
// 3.1 on any GPU and the 4.x ML model on RDNA 4; it is loaded from the user folder's
// "fidelityfx" folder (ffx_files.h), never shipped.

#pragma once

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <vulkan/vulkan_core.h>

#include "common/common_types.h"

namespace Vulkan {

class Device;
class MemoryAllocator;
class Scheduler;

/// AMD's swapchain replaces vkCreateSwapchainKHR, vkGetSwapchainImagesKHR,
/// vkAcquireNextImageKHR, vkQueuePresentKHR and vkSetHdrMetadataEXT, and generates frames inside
/// its present. Created by the Swapchain, which routes those calls here while it lives.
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

    /// One frame's inputs for frame generation, as the Ocarina upscaler hands them to DLSS.
    struct PrepareInputs {
        VkImage depth{};        ///< D32, [0,1], not inverted, in GENERAL
        VkImage motion{};       ///< R16G16 in render pixels towards the previous frame, in GENERAL
        VkExtent2D render_size{};
        VkExtent2D depth_size{};
        std::array<f32, 2> jitter{};
        bool reset{};
        std::array<f32, 16> view_projection{}; ///< Row-major, clip depth -1 to 1
    };

    /// "AMD FSR Frame Generation" is the chosen frame generation, frame generation is on, and
    /// the game is Ocarina of Time.
    [[nodiscard]] static bool Wanted();

    /// The newest frame generation and swapchain AMD's runtime offers for this device, after
    /// logging every version it offers. None without the runtime files or an offer.
    [[nodiscard]] static std::optional<Providers> FindProviders(const Device& device);

    /// The instance whose swapchain presents, if any.
    [[nodiscard]] static AmdFrameGen* Active();

    /// Null (logged) without the runtime, an offer or the device's frame generation queues.
    [[nodiscard]] static std::unique_ptr<AmdFrameGen> Create(const Device& device,
                                                             Scheduler& scheduler);

    ~AmdFrameGen();

    /// Creates AMD's swapchain, or recreates it in place (resize, present mode).
    VkResult CreateSwapchain(const VkSwapchainCreateInfoKHR& ci, VkSwapchainKHR& swapchain);
    [[nodiscard]] std::vector<VkImage> GetImages() const;
    VkResult AcquireNextImage(u64 timeout, VkSemaphore semaphore, u32* image_index) const;
    /// Presents on the game (graphics) queue. The caller must not hold the scheduler's submit
    /// mutex: AMD's swapchain submits to that queue through it.
    VkResult Present(const VkPresentInfoKHR& present_info);
    void SetHdrMetadata(const VkHdrMetadataEXT& metadata) const;
    /// A frame came with Ocarina's inputs within the last second (Prepare), so frames are
    /// generated. Not with Game upscaling Off: the game's own upscaler gives none.
    [[nodiscard]] bool Generating() const;
    /// Waits for AMD's presents in flight, before the device idles for a recreation.
    void WaitForPresents();
    /// Turns generation on for the frame being made and records AMD's prepare pass with its
    /// inputs. A frame presented without it is presented as rendered.
    void Prepare(Scheduler& scheduler, const PrepareInputs& in);
    /// Builds the frame being presented without the HUD: the frame, with the scene before the
    /// HUD over the game's area when it is shown 1:1. AMD finds the HUD where the two differ and
    /// keeps it from the real frame. Without a scene the HUD-less image is the frame itself, in
    /// which AMD finds no HUD.
    void ComposeHudless(MemoryAllocator& allocator, Scheduler& scheduler, VkImage frame_image,
                        VkFormat frame_format, VkExtent2D frame_extent, VkImage scene,
                        VkExtent2D scene_extent, const VkRect2D& screen);
    /// The game's area of the presented image, from its area of the frame (the rest is letterbox).
    void SetGenerationRect(const VkRect2D& guest, VkExtent2D frame_extent,
                           VkExtent2D swapchain_extent);

private:
    struct Impl;
    explicit AmdFrameGen(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl;
};

} // namespace Vulkan
