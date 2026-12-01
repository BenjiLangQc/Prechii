// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <memory>
#include <span>
#include <vector>

#include "common/common_types.h"
#include "video_core/ocarina_upscale.h"
#include "video_core/renderer_vulkan/vk_update_descriptor.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"

namespace Vulkan {

class DescriptorPool;
class Device;
class MemoryAllocator;
class Scheduler;
class StagingBufferPool;

/// The temporal upscaler Ocarina uses this session: the settings, EDEN_NX2_DLSS_REPLACEMENT,
/// DLSS availability, and native when FSR 3.1 is unsupported on the device.
[[nodiscard]] VideoCommon::OcarinaUpscaleBackend ResolveOcarinaUpscaler(const Device& device);

/// Where a skinned mesh keeps the inputs the replay reads, in vertex buffer 0. The extra joints
/// and weights are the 5th to 8th influences; without them they point at the first ones and
/// `extra_count` is 0.
struct OcarinaActorLayout {
    u32 stride{};
    u32 position_offset{};
    VkFormat joints_format{};
    u32 joints_offset{};
    VkFormat weights_format{};
    u32 weights_offset{};
    VkFormat extra_joints_format{};
    u32 extra_joints_offset{};
    VkFormat extra_weights_format{};
    u32 extra_weights_offset{};
    u32 joint_count{}; ///< 1 to 4
    u32 extra_count{}; ///< 0 to 4
    bool operator==(const OcarinaActorLayout&) const = default;
};

/// A skinned mesh as read from guest memory, the indices rebased to the vertices read. Immutable
/// once made: the rasterizer keeps it across frames and the replay uploads it to the GPU once.
struct OcarinaActorMeshData {
    OcarinaActorLayout layout;
    std::vector<u8> vertices;
    std::vector<u32> indices;
};

/// One skinned draw of this frame with its pose last frame: bones are 3x4 row-major matrices
/// (12 floats each), shared by the draws of one character.
struct OcarinaActorMesh {
    std::shared_ptr<const OcarinaActorMeshData> mesh;
    std::array<f32, 4> current_origin;
    std::array<f32, 4> previous_origin;
    std::shared_ptr<const std::vector<f32>> current_bones;
    std::shared_ptr<const std::vector<f32>> previous_bones;
};

class OcarinaUpscaler {
public:
    OcarinaUpscaler(const Device& device, Scheduler& scheduler, DescriptorPool& pool,
                   ComputePassDescriptorQueue& queue, MemoryAllocator& allocator,
                   StagingBufferPool& staging, VideoCommon::OcarinaUpscaleBackend backend);
    ~OcarinaUpscaler();

    [[nodiscard]] bool EvaluationFailed() const;
    /// Save the 1440p temporal scene copy before the game adds its HUD.
    void SaveSceneReference(VkImageView color);
    /// Composite the HUD from the guest image over the matching 4K scene.
    void Composite4k(VkImageView native_composite, u64 frame);
    /// Copy the scene colour once the fog is drawn, before the glows and particles that have no
    /// motion vectors of their own.
    void SaveEffectsBase(VkImageView scene, VkExtent2D extent, u64 frame);
    /// Mark the pixels those glows and particles changed since SaveEffectsBase, so Record can
    /// tell the temporal upscaler to use this frame's colour there.
    void MarkEffects(VkImageView scene, u64 frame);
    VkImage CompositedImage() const;
    VkImageView CompositedView() const;
    /// Composite4k with the scene before the HUD in place of the guest image: the 4K scene
    /// without the HUD, encoded as the presented one (AMD frame generation's HUD-less input).
    void CompositeHudless4k(u64 frame);
    VkImage HudlessImage() const;
    /// The HUD-less input for a game area that isn't 4K: the presented frame (frame_view, with
    /// the game at offset) outside the HUD, the 4K scene scaled to extent under it. Null unless
    /// CompositeHudless4k ran this frame.
    VkImage HudlessForWindow(VkImageView frame_view, VkOffset2D offset, VkExtent2D extent,
                             u64 frame);

    /// Queue motion, temporal evaluation and guest writeback for one frame. A false return leaves
    /// the guest dispatch in charge. The scheduler checks EvaluationFailed before skipping it.
    bool Record(VkImageView color, VkImageView depth, VkImageView target, VkExtent2D extent,
                VkExtent2D output_extent, VkExtent2D target_extent, const std::array<f32, 16>& current,
                const std::array<f32, 16>& previous, std::span<const OcarinaActorMesh> actors,
                VkImage depth_image, u64 frame, std::array<f32, 2> jitter = {},
                VkExtent2D depth_extent = {});

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

} // namespace Vulkan
