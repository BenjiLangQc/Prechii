// SPDX-FileCopyrightText: Copyright 2026 Prechii contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <atomic>
#include <mutex>

#include "common/logging.h"
#include "common/settings.h"
#include "video_core/renderer_vulkan/present/amd_frame_gen.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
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

std::atomic<AmdFrameGen*> g_active{};

/// AMD's swapchain submits to the game queue from its own threads, and Prechii's threads submit
/// to it under the scheduler's submit mutex. VkQueueInfoFFXAPI::submitFunc has no queue or
/// context argument, so the one game queue lives here.
struct GameQueue {
    VkQueue queue{};
    PFN_vkQueueSubmit submit{};
    std::mutex* mutex{};
} g_game_queue;

VkResult SubmitToGameQueue(uint32_t count, const VkSubmitInfo* submits, VkFence fence) {
    std::scoped_lock lock{*g_game_queue.mutex};
    return g_game_queue.submit(g_game_queue.queue, count, submits, fence);
}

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

struct AmdFrameGen::Impl {
    const Device& device;
    Scheduler& scheduler;
    std::shared_ptr<const FfxRuntime::Api> api;
    Providers providers;
    ffxContext swapchain_context{};
    ffxContext frame_gen_context{};
    ffxQueryDescSwapchainReplacementFunctionsVK functions{};
    VkSwapchainKHR swapchain{};
    VkExtent2D display_size{};
    VkFormat format{};
    bool hdr{};
    u64 frame_id{};
    std::optional<u64> configured;
    FfxApiRect2D generation_rect{};

    void Configure(bool enabled) {
        ffxConfigureDescFrameGeneration config{};
        config.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
        config.swapChain = swapchain;
        config.frameGenerationCallback = &Generate;
        config.frameGenerationCallbackUserContext = this;
        config.frameGenerationEnabled = enabled;
        config.allowAsyncWorkloads = true;
        config.generationRect = generation_rect;
        config.frameID = frame_id;
        if (const auto result = api->configure(&frame_gen_context, &config.header);
            result != FFX_API_RETURN_OK) {
            LOG_ERROR(Render_Vulkan, "AMD FSR frame generation: ffxConfigure returned {}", result);
        }
        configured = frame_id;
    }

    /// AMD's swapchain calls this inside present to record frame generation.
    static ffxReturnCode_t Generate(ffxDispatchDescFrameGeneration* params, void* context) {
        auto* const self = static_cast<Impl*>(context);
        params->backbufferTransferFunction = self->hdr ? FFX_API_BACKBUFFER_TRANSFER_FUNCTION_PQ
                                                       : FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SRGB;
        if (self->hdr) {
            params->minMaxLuminance[0] = 0.0f;
            params->minMaxLuminance[1] = 10000.0f;
        }
        return self->api->dispatch(&self->frame_gen_context, &params->header);
    }

    void WaitForPresents() {
        if (swapchain_context == nullptr) {
            return;
        }
        ffxDispatchDescFrameGenerationSwapChainWaitForPresentsVK wait{};
        wait.header.type = FFX_API_DISPATCH_DESC_TYPE_FGSWAPCHAIN_WAIT_FOR_PRESENTS_VK;
        api->dispatch(&swapchain_context, &wait.header);
    }

    void DestroyFrameGenContext() {
        if (frame_gen_context == nullptr) {
            return;
        }
        WaitForPresents();
        {
            // Called on the present thread (a resize), so not through the GPU thread's scheduler
            std::scoped_lock lock{scheduler.submit_mutex};
            void(device.GetLogical().WaitIdle());
        }
        api->destroy_context(&frame_gen_context, nullptr);
        frame_gen_context = nullptr;
    }

    bool CreateFrameGenContext() {
        ffxCreateBackendVKDesc backend{};
        backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
        backend.deviceContext = DeviceContext(device);
        ffxOverrideVersion version_override{};
        version_override.header.type = FFX_API_DESC_TYPE_OVERRIDE_VERSION;
        version_override.versionId = providers.frame_generation.id;
        ffxCreateContextDescFrameGenerationVersion version{};
        version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_VERSION;
        version.version = FFX_FRAMEGENERATION_VERSION;
        ffxCreateContextDescFrameGeneration desc{};
        desc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;
        // Ocarina's depth is [0,1], finite and not inverted; the motion is in render pixels.
        desc.flags = FFX_FRAMEGENERATION_ENABLE_ASYNC_WORKLOAD_SUPPORT |
                     (hdr ? FFX_FRAMEGENERATION_ENABLE_HIGH_DYNAMIC_RANGE : 0U);
        desc.displaySize = {display_size.width, display_size.height};
        // The scene is at most the display or the game's 4K output.
        desc.maxRenderSize = {(std::max)(display_size.width, 3840U),
                              (std::max)(display_size.height, 2160U)};
        desc.backBufferFormat = ffxApiGetSurfaceFormatVK(format);
        desc.header.pNext = &backend.header;
        backend.header.pNext = &version.header;
        version.header.pNext = &version_override.header;
        if (const auto result = api->create_context(&frame_gen_context, &desc.header, nullptr);
            result != FFX_API_RETURN_OK) {
            LOG_ERROR(Render_Vulkan, "AMD FSR frame generation: ffxCreateContext returned {}",
                      result);
            frame_gen_context = nullptr;
            return false;
        }
        LOG_INFO(Render_Vulkan, "AMD FSR frame generation {}: context for {}x{} {}",
                 providers.frame_generation.name, display_size.width, display_size.height,
                 hdr ? "HDR10" : "SDR");
        configured.reset();
        return true;
    }
};

AmdFrameGen::AmdFrameGen(std::unique_ptr<Impl> impl_) : impl{std::move(impl_)} {}

AmdFrameGen::~AmdFrameGen() {
    AmdFrameGen* self = this;
    g_active.compare_exchange_strong(self, nullptr);
    auto& state = *impl;
    if (state.swapchain_context == nullptr) {
        return;
    }
    state.DestroyFrameGenContext();
    state.api->destroy_context(&state.swapchain_context, nullptr);
    // After the context, as AMD's header asks; pContext is the frame generation swapchain.
    if (state.functions.pOutDestroySwapchainFFXAPI != nullptr && state.swapchain != nullptr) {
        state.functions.pOutDestroySwapchainFFXAPI(*state.device.GetLogical(), state.swapchain,
                                                   nullptr, state.swapchain);
    }
}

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

AmdFrameGen* AmdFrameGen::Active() {
    return g_active.load(std::memory_order_acquire);
}

std::unique_ptr<AmdFrameGen> AmdFrameGen::Create(const Device& device, Scheduler& scheduler) {
    if (!device.HasFrameGenQueues()) {
        LOG_WARNING(Render_Vulkan, "AMD FSR frame generation: the device has no queues for "
                                   "AMD's swapchain (chosen after the game started?)");
        return nullptr;
    }
    auto providers = FindProviders(device);
    if (!providers) {
        return nullptr;
    }
    g_game_queue = {
        .queue = *device.GetGraphicsQueue(),
        .submit = device.GetDispatchLoader().vkQueueSubmit,
        .mutex = &scheduler.submit_mutex,
    };
    auto impl = std::make_unique<Impl>(Impl{
        .device = device,
        .scheduler = scheduler,
        .api = FfxRuntime::Acquire(FfxRuntime::Effect::FrameGeneration),
        .providers = std::move(*providers),
    });
    return std::unique_ptr<AmdFrameGen>(new AmdFrameGen(std::move(impl)));
}

VkResult AmdFrameGen::CreateSwapchain(const VkSwapchainCreateInfoKHR& ci,
                                      VkSwapchainKHR& swapchain) {
    auto& state = *impl;
    const bool resized = state.display_size.width != ci.imageExtent.width ||
                         state.display_size.height != ci.imageExtent.height ||
                         state.format != ci.imageFormat;
    state.display_size = ci.imageExtent;
    state.format = ci.imageFormat;
    if (state.generation_rect.width == 0 || resized) {
        state.generation_rect = {0, 0, static_cast<s32>(ci.imageExtent.width),
                                 static_cast<s32>(ci.imageExtent.height)};
    }
    state.hdr = ci.imageColorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT;
    if (state.swapchain_context != nullptr) {
        // In place: AMD's swapchain stays (ffx_api_framegeneration_vk.h:129).
        if (resized) {
            state.DestroyFrameGenContext();
        }
        VkSwapchainCreateInfoKHR info = ci;
        info.oldSwapchain = VK_NULL_HANDLE;
        const VkResult result = state.functions.pOutCreateSwapchainFFXAPI(
            *state.device.GetLogical(), &info, nullptr, &state.swapchain, state.swapchain);
        if (result != VK_SUCCESS) {
            return result;
        }
        swapchain = state.swapchain;
        if (state.frame_gen_context == nullptr && !state.CreateFrameGenContext()) {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        g_active.store(this, std::memory_order_release);
        return VK_SUCCESS;
    }
    const auto& device = state.device;
    const auto queue = [](const Device::FrameGenQueue& frame_gen_queue) {
        return VkQueueInfoFFXAPI{.queue = *frame_gen_queue.queue,
                                 .familyIndex = frame_gen_queue.family,
                                 .submitFunc = nullptr};
    };
    ffxOverrideVersion version_override{};
    version_override.header.type = FFX_API_DESC_TYPE_OVERRIDE_VERSION;
    version_override.versionId = state.providers.swapchain.id;
    ffxCreateContextDescFrameGenerationSwapChainVersionVK version{};
    version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_VERSION_VK;
    version.header.pNext = &version_override.header;
    version.version = FFX_FRAMEGENERATION_SWAPCHAIN_VK_VERSION;
    ffxCreateContextDescFrameGenerationSwapChainVK desc{};
    desc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FGSWAPCHAIN_VK;
    desc.header.pNext = &version.header;
    desc.physicalDevice = static_cast<VkPhysicalDevice>(device.GetPhysical());
    desc.device = *device.GetLogical();
    state.swapchain = VK_NULL_HANDLE;
    desc.swapchain = &state.swapchain;
    desc.allocator = nullptr;
    desc.createInfo = ci;
    desc.createInfo.oldSwapchain = VK_NULL_HANDLE;
    desc.gameQueue = {.queue = *device.GetGraphicsQueue(),
                      .familyIndex = device.GetGraphicsFamily(),
                      .submitFunc = &SubmitToGameQueue};
    desc.asyncComputeQueue = queue(device.GetFrameGenComputeQueue());
    desc.presentQueue = queue(device.GetFrameGenPresentQueue());
    desc.imageAcquireQueue = queue(device.GetFrameGenAcquireQueue());
    if (const auto result = state.api->create_context(&state.swapchain_context, &desc.header,
                                                      nullptr);
        result != FFX_API_RETURN_OK) {
        LOG_ERROR(Render_Vulkan, "AMD FSR frame generation swapchain: ffxCreateContext returned {}",
                  result);
        state.swapchain_context = nullptr;
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    state.functions.header.type = FFX_API_QUERY_DESC_TYPE_FGSWAPCHAIN_FUNCTIONS_VK;
    if (state.api->query(&state.swapchain_context, &state.functions.header) !=
            FFX_API_RETURN_OK ||
        state.functions.pOutQueuePresentKHR == nullptr) {
        LOG_ERROR(Render_Vulkan, "AMD FSR frame generation swapchain: no replacement functions");
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    LOG_INFO(Render_Vulkan, "AMD FSR frame generation swapchain {}: {}x{}, {} images",
             state.providers.swapchain.name, ci.imageExtent.width, ci.imageExtent.height,
             ci.minImageCount);
    swapchain = state.swapchain;
    if (!state.CreateFrameGenContext()) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
#ifdef EGLANTINE_STREAMLINE
    if (Settings::values.nvidia_dlss.GetValue()) {
        // AMD's swapchain calls the driver's present, not Streamline's hooked one
        LOG_WARNING(Render_Vulkan,
                    "AMD FSR frame generation with NVIDIA DLSS upscaling: Streamline doesn't see "
                    "the presents, so it warns that its per-frame bookkeeping doesn't run");
    }
#endif
    g_active.store(this, std::memory_order_release);
    return VK_SUCCESS;
}

std::vector<VkImage> AmdFrameGen::GetImages() const {
    const auto& state = *impl;
    u32 count = 0;
    state.functions.pOutGetSwapchainImagesKHR(*state.device.GetLogical(), state.swapchain, &count,
                                              nullptr);
    std::vector<VkImage> images(count);
    state.functions.pOutGetSwapchainImagesKHR(*state.device.GetLogical(), state.swapchain, &count,
                                              images.data());
    images.resize(count);
    return images;
}

VkResult AmdFrameGen::AcquireNextImage(u64 timeout, VkSemaphore semaphore,
                                       u32* image_index) const {
    return impl->functions.pOutAcquireNextImageKHR(*impl->device.GetLogical(), impl->swapchain,
                                                   timeout, semaphore, VK_NULL_HANDLE,
                                                   image_index);
}

VkResult AmdFrameGen::Present(const VkPresentInfoKHR& present_info) {
    auto& state = *impl;
    if (state.frame_gen_context != nullptr && state.configured != state.frame_id) {
        // No inputs this frame: present it as rendered
        state.Configure(false);
    }
    const VkResult result =
        state.functions.pOutQueuePresentKHR(*state.device.GetGraphicsQueue(), &present_info);
    ++state.frame_id;
    return result;
}

void AmdFrameGen::SetHdrMetadata(const VkHdrMetadataEXT& metadata) const {
    if (impl->functions.pOutSetHdrMetadataEXT != nullptr) {
        impl->functions.pOutSetHdrMetadataEXT(*impl->device.GetLogical(), 1, &impl->swapchain,
                                              &metadata);
    }
}

void AmdFrameGen::WaitForPresents() {
    impl->WaitForPresents();
}

void AmdFrameGen::SetGenerationRect(const VkRect2D& guest, VkExtent2D frame_extent,
                                    VkExtent2D swapchain_extent) {
    if (guest.extent.width == 0 || guest.extent.height == 0) {
        return;
    }
    const auto scaled = [](s64 value, u32 to, u32 from) {
        return static_cast<s32>(std::clamp<s64>(value * to / (std::max)(from, 1U), 0, to));
    };
    const s32 left = scaled(guest.offset.x, swapchain_extent.width, frame_extent.width);
    const s32 top = scaled(guest.offset.y, swapchain_extent.height, frame_extent.height);
    impl->generation_rect = {
        left,
        top,
        (std::min)(scaled(guest.extent.width, swapchain_extent.width, frame_extent.width),
                   static_cast<s32>(swapchain_extent.width) - left),
        (std::min)(scaled(guest.extent.height, swapchain_extent.height, frame_extent.height),
                   static_cast<s32>(swapchain_extent.height) - top),
    };
}

} // namespace Vulkan
