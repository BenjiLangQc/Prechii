// SPDX-FileCopyrightText: Copyright 2026 Prechii contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include <vector>

#include "common/logging.h"
#include "common/settings.h"
#include "video_core/renderer_vulkan/present/amd_frame_gen.h"
#include "video_core/vulkan_common/ffx_runtime.h"
#include "video_core/vulkan_common/vulkan_device.h"

#include "api/include/vk/ffx_api_vk.h"
// AMD's header wraps its deprecated structs in "#pragma FFX_PRAGMA_WARNING_PUSH", which clang
// doesn't expand
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunknown-pragmas"
#endif
#include "framegeneration/include/ffx_framegeneration.h"
#include "framegeneration/include/vk/ffx_api_framegeneration_vk.h"
#ifdef __clang__
#pragma clang diagnostic pop
#endif

namespace Vulkan {
namespace {

VkDeviceContext DeviceContext(const Device& device) {
    return VkDeviceContext{
        .vkDevice = *device.GetLogical(),
        .vkPhysicalDevice = static_cast<VkPhysicalDevice>(device.GetPhysical()),
        .vkDeviceProcAddr = device.GetDispatchLoader().vkGetDeviceProcAddr,
    };
}

/// The versions AMD's runtime offers for an effect on this device, newest first.
std::vector<AmdFrameGen::Provider> Offered(const FfxRuntime::Api& api, const Device& device,
                                           u64 create_desc_type) {
    VkDeviceContext vk_context = DeviceContext(device);
    u64 count = 0;
    ffxQueryDescGetVersions versions{};
    versions.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
    versions.createDescType = create_desc_type;
    versions.device = &vk_context;
    versions.outputCount = &count;
    if (api.query(nullptr, &versions.header) != FFX_API_RETURN_OK || count == 0) {
        return {};
    }
    std::vector<u64> ids(count);
    std::vector<const char*> names(count);
    versions.versionIds = ids.data();
    versions.versionNames = names.data();
    if (api.query(nullptr, &versions.header) != FFX_API_RETURN_OK) {
        return {};
    }
    std::vector<AmdFrameGen::Provider> offered;
    for (u64 i = 0; i < count; ++i) {
        offered.push_back({ids[i], names[i] ? names[i] : "?"});
    }
    return offered;
}

std::string Names(const std::vector<AmdFrameGen::Provider>& providers) {
    std::string names;
    for (const auto& provider : providers) {
        names += (names.empty() ? "" : ", ") + provider.name;
    }
    return names.empty() ? std::string{"none"} : names;
}

} // Anonymous namespace

bool AmdFrameGen::Wanted() {
    return Settings::values.frame_gen.GetValue() &&
           Settings::values.frame_gen_type.GetValue() == Settings::FrameGenType::AmdFsr;
}

std::optional<AmdFrameGen::Providers> AmdFrameGen::FindProviders(const Device& device) {
    const auto api = FfxRuntime::Acquire(FfxRuntime::Effect::FrameGeneration);
    if (!api) {
        return std::nullopt;
    }
    const auto frame_generation =
        Offered(*api, device, FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION);
    const auto swapchain = Offered(*api, device, FFX_API_CREATE_CONTEXT_DESC_TYPE_FGSWAPCHAIN_VK);
    LOG_INFO(Render_Vulkan,
             "AMD FSR frame generation on {}: frame generation offered {}; swapchain offered {}",
             device.GetModelName(), Names(frame_generation), Names(swapchain));
    if (frame_generation.empty() || swapchain.empty()) {
        return std::nullopt;
    }
    LOG_INFO(Render_Vulkan, "AMD FSR frame generation: using frame generation {}, swapchain {}",
             frame_generation.front().name, swapchain.front().name);
    return Providers{frame_generation.front(), swapchain.front()};
}

} // namespace Vulkan
