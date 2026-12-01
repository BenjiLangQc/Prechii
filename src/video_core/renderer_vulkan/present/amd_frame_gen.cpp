// SPDX-FileCopyrightText: Copyright 2026 Prechii contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>

#include "common/logging.h"
#include "common/settings.h"
#include "video_core/frame_gen_choice.h"
#include "video_core/renderer_vulkan/present/amd_frame_gen.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/vulkan_common/vulkan_memory_allocator.h"
#include "video_core/vulkan_common/ffx_runtime.h"
#include "video_core/vulkan_common/vulkan_device.h"
#ifdef EGLANTINE_STREAMLINE
#include "video_core/vulkan_common/streamline.h"
#endif

#include "api/include/vk/ffx_api_vk.h"
// AMD's header wraps its deprecated structs in "#pragma FFX_PRAGMA_WARNING_PUSH", which clang
// and GCC don't expand
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunknown-pragmas"
#endif
#include "framegeneration/include/ffx_framegeneration.h"
#include "framegeneration/include/vk/ffx_api_framegeneration_vk.h"
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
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

struct CameraBasis {
    std::array<f32, 3> position;
    std::array<f32, 3> right;
    std::array<f32, 3> up;
    std::array<f32, 3> forward;
    f32 near_plane;
    f32 far_plane;
    f32 vertical_fov;
};

/// The camera's position, axes and planes out of the scene's view-projection, as the DLSS-G
/// path finds them (vk_streamline_dlss.cpp SetCamera).
std::optional<CameraBasis> FindCamera(const std::array<f32, 16>& view_projection) {
    using Vector3 = std::array<f64, 3>;
    const auto row = [&](size_t index) {
        return std::array<f64, 4>{view_projection[index * 4], view_projection[index * 4 + 1],
                                  view_projection[index * 4 + 2], view_projection[index * 4 + 3]};
    };
    const auto dot = [](const Vector3& a, const Vector3& b) {
        return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    };
    const auto xyz = [](const std::array<f64, 4>& r) { return Vector3{r[0], r[1], r[2]}; };
    auto clip_x = row(0);
    auto clip_y = row(1);
    auto clip_z = row(2);
    auto clip_w = row(3);
    const f64 scale = std::hypot(clip_w[0], clip_w[1], clip_w[2]);
    if (!std::isfinite(scale) || scale < 1e-12) {
        return std::nullopt;
    }
    // Clip w is then the distance along the view direction.
    for (auto* r : {&clip_x, &clip_y, &clip_z, &clip_w}) {
        for (f64& value : *r) {
            value /= scale;
        }
    }
    const Vector3 forward = xyz(clip_w);
    const auto determinant = [](const std::array<Vector3, 3>& m) {
        return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) -
               m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
               m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
    };
    // The eye is where clip x, y and w are all zero (Cramer's rule).
    const std::array<Vector3, 3> system{xyz(clip_x), xyz(clip_y), forward};
    const Vector3 rhs{-clip_x[3], -clip_y[3], -clip_w[3]};
    const f64 det = determinant(system);
    if (!std::isfinite(det) || std::abs(det) < 1e-12) {
        return std::nullopt;
    }
    Vector3 position{};
    for (size_t column = 0; column < 3; ++column) {
        auto replaced = system;
        for (size_t i = 0; i < 3; ++i) {
            replaced[i][column] = rhs[i];
        }
        position[column] = determinant(replaced) / det;
    }
    const auto without = [&](Vector3 v, const Vector3& direction) {
        const f64 amount = dot(v, direction);
        for (size_t i = 0; i < 3; ++i) {
            v[i] -= amount * direction[i];
        }
        return v;
    };
    const auto normalize = [&](const Vector3& v) -> std::optional<Vector3> {
        const f64 length = std::sqrt(dot(v, v));
        if (!std::isfinite(length) || length < 1e-9) {
            return std::nullopt;
        }
        return Vector3{v[0] / length, v[1] / length, v[2] / length};
    };
    const auto right = normalize(without(xyz(clip_x), forward));
    if (!right) {
        return std::nullopt;
    }
    const auto up = normalize(without(without(xyz(clip_y), forward), *right));
    if (!up) {
        return std::nullopt;
    }
    // In view space, clip depth (0 to 1) is (a * z + b) / z
    const f64 a = 0.5 * dot(xyz(clip_z), forward) + 0.5;
    const f64 b = 0.5 * (dot(xyz(clip_z), position) + clip_z[3]);
    const f64 near_plane = -b / a;
    f64 far_plane = b / (1.0 - a);
    const f64 projection_y = dot(xyz(clip_y), *up);
    if (!std::isfinite(near_plane) || near_plane <= 0.0 || projection_y <= 0.0) {
        return std::nullopt;
    }
    if (!std::isfinite(far_plane) || far_plane <= near_plane) {
        far_plane = near_plane * 100000.0;
    }
    const auto to_f32 = [](const Vector3& v) {
        return std::array<f32, 3>{static_cast<f32>(v[0]), static_cast<f32>(v[1]),
                                  static_cast<f32>(v[2])};
    };
    return CameraBasis{
        .position = to_f32(position),
        .right = to_f32(*right),
        .up = to_f32(*up),
        .forward = to_f32(forward),
        .near_plane = static_cast<f32>(near_plane),
        .far_plane = static_cast<f32>(far_plane),
        .vertical_fov = static_cast<f32>(2.0 * std::atan(1.0 / projection_y)),
    };
}

FfxApiResource Resource(VkImage image, VkFormat format, VkExtent2D size, u32 usage) {
    FfxApiResource resource{};
    resource.resource = reinterpret_cast<void*>(image);
    resource.description.type = FFX_API_RESOURCE_TYPE_TEXTURE2D;
    resource.description.format = ffxApiGetSurfaceFormatVK(format);
    resource.description.width = size.width;
    resource.description.height = size.height;
    resource.description.depth = 1;
    resource.description.mipCount = 1;
    resource.description.flags = 0;
    resource.description.usage = usage;
    resource.state = FFX_API_RESOURCE_STATE_COMPUTE_READ;
    return resource;
}

VkImageMemoryBarrier Barrier(VkImage image, VkImageAspectFlags aspect, VkAccessFlags src_access,
                             VkAccessFlags dst_access, VkImageLayout old_layout,
                             VkImageLayout new_layout) {
    return VkImageMemoryBarrier{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .pNext = nullptr,
        .srcAccessMask = src_access,
        .dstAccessMask = dst_access,
        .oldLayout = old_layout,
        .newLayout = new_layout,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image,
        .subresourceRange = {aspect, 0, 1, 0, 1},
    };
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
    std::optional<std::chrono::steady_clock::time_point> last_prepare;
    bool logged_generation{};
    // HUD-less back buffers, one per frame in flight: generation reads frame N's while frame
    // N+1 is made.
    std::array<vk::Image, 3> hudless;
    VkExtent2D hudless_extent{};
    VkFormat hudless_format{};
    bool hudless_ready{};
    std::optional<bool> logged_hudless; ///< Whether the last logged input was the scene

    [[nodiscard]] VkImage HudlessFor(u64 frame) const {
        return *hudless[frame % hudless.size()];
    }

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
        if (enabled && hudless_ready && hudless_extent.width == display_size.width &&
            hudless_extent.height == display_size.height && hudless_format == format) {
            config.HUDLessColor = Resource(HudlessFor(frame_id), hudless_format, hudless_extent, 0);
            config.HUDLessColor.state = FFX_API_RESOURCE_STATE_GENERIC_READ;
        }
        if (const auto result = api->configure(&frame_gen_context, &config.header);
            result != FFX_API_RETURN_OK) {
            LOG_ERROR(Render_Vulkan, "AMD FSR frame generation: ffxConfigure returned {}", result);
        }
        configured = frame_id;
    }

    /// AMD's swapchain calls this inside present to record frame generation.
    static ffxReturnCode_t Generate(ffxDispatchDescFrameGeneration* params, void* context) {
        auto* const self = static_cast<Impl*>(context);
        if (!std::exchange(self->logged_generation, true)) {
            LOG_INFO(Render_Vulkan,
                     "AMD FSR frame generation: AMD's swapchain asks for {} generated frame(s) "
                     "per real frame",
                     params->numGeneratedFrames);
        }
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
                     (hdr ? u32{FFX_FRAMEGENERATION_ENABLE_HIGH_DYNAMIC_RANGE} : 0U);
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

bool AmdFrameGen::Generating() const {
    return impl->last_prepare &&
           std::chrono::steady_clock::now() - *impl->last_prepare < std::chrono::seconds{1};
}

bool AmdFrameGen::Wanted() {
    // Only Ocarina hands it depth, motion and the camera (vk_ocarina_camera_motion.cpp)
    const bool wanted = Settings::values.frame_gen.GetValue() &&
                        Settings::values.frame_gen_type.GetValue() ==
                            Settings::FrameGenType::AmdFsr &&
                        Settings::GetCurrentProgramID() == VideoCore::OCARINA_PROGRAM_ID;
#ifdef EGLANTINE_STREAMLINE
    // DLSS-G loaded at boot owns the swapchain
    return wanted && !Streamline::FrameGenSession();
#else
    return wanted;
#endif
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

void AmdFrameGen::Prepare(Scheduler& scheduler, const PrepareInputs& in) {
    auto& state = *impl;
    if (state.frame_gen_context == nullptr || state.configured == state.frame_id) {
        return;
    }
    if (in.depth_size.width != in.render_size.width ||
        in.depth_size.height != in.render_size.height) {
        // AMD reads depth and motion at one size
        static bool logged{};
        if (!std::exchange(logged, true)) {
            LOG_WARNING(Render_Vulkan,
                        "AMD FSR frame generation: depth is {}x{}, the scene {}x{}; frames aren't "
                        "generated",
                        in.depth_size.width, in.depth_size.height, in.render_size.width,
                        in.render_size.height);
        }
        return;
    }
    const auto camera = FindCamera(in.view_projection);
    if (!camera) {
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    const f32 elapsed =
        state.last_prepare
            ? std::chrono::duration<f32, std::milli>(now - *state.last_prepare).count()
            : 16.67f;
    state.last_prepare = now;
    state.Configure(true);

    ffxDispatchDescFrameGenerationPrepareV2 prepare{};
    prepare.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2;
    prepare.frameID = state.frame_id;
    prepare.flags = 0;
    prepare.renderSize = {in.render_size.width, in.render_size.height};
    prepare.jitterOffset = {in.jitter[0], in.jitter[1]};
    prepare.motionVectorScale = {1.0f, 1.0f};
    prepare.frameTimeDelta = elapsed;
    prepare.reset = in.reset;
    prepare.cameraNear = camera->near_plane;
    prepare.cameraFar = camera->far_plane;
    prepare.cameraFovAngleVertical = camera->vertical_fov;
    prepare.viewSpaceToMetersFactor = 1.0f;
    prepare.depth = Resource(in.depth, VK_FORMAT_D32_SFLOAT, in.render_size,
                             FFX_API_RESOURCE_USAGE_DEPTHTARGET);
    prepare.motionVectors = Resource(in.motion, VK_FORMAT_R16G16_SFLOAT, in.render_size, 0);
    std::ranges::copy(camera->position, prepare.cameraPosition);
    std::ranges::copy(camera->up, prepare.cameraUp);
    std::ranges::copy(camera->right, prepare.cameraRight);
    std::ranges::copy(camera->forward, prepare.cameraForward);

    scheduler.RequestOutsideRenderPassOperationContext();
    scheduler.Record([impl = impl.get(), prepare, depth = in.depth,
                      motion = in.motion](vk::CommandBuffer cmdbuf) {
        constexpr VkAccessFlags WRITES =
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
            VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        // The inputs stay in GENERAL otherwise; AMD reads them as sampled images
        const std::array to_read{
            Barrier(depth, VK_IMAGE_ASPECT_DEPTH_BIT, WRITES, VK_ACCESS_SHADER_READ_BIT,
                    VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL),
            Barrier(motion, VK_IMAGE_ASPECT_COLOR_BIT, WRITES, VK_ACCESS_SHADER_READ_BIT,
                    VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL),
        };
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, {}, {}, to_read);
        ffxDispatchDescFrameGenerationPrepareV2 recorded = prepare;
        recorded.commandList = static_cast<void*>(*cmdbuf);
        if (const auto result = impl->api->dispatch(&impl->frame_gen_context, &recorded.header);
            result != FFX_API_RETURN_OK) {
            static bool logged{};
            if (!std::exchange(logged, true)) {
                LOG_ERROR(Render_Vulkan, "AMD FSR frame generation: prepare returned {}", result);
            }
        }
        const std::array back{
            Barrier(depth, VK_IMAGE_ASPECT_DEPTH_BIT, VK_ACCESS_SHADER_READ_BIT, 0,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL),
            Barrier(motion, VK_IMAGE_ASPECT_COLOR_BIT, VK_ACCESS_SHADER_READ_BIT, 0,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL),
        };
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, {}, {}, back);
    });
}

void AmdFrameGen::ComposeHudless(MemoryAllocator& allocator, Scheduler& scheduler,
                                 VkImage frame_image, VkFormat frame_format,
                                 VkExtent2D frame_extent, VkImage scene, VkExtent2D scene_extent,
                                 const VkRect2D& screen) {
    auto& state = *impl;
    if (state.frame_gen_context == nullptr) {
        return;
    }
    const bool fresh = !state.hudless[0] || state.hudless_extent.width != frame_extent.width ||
                       state.hudless_extent.height != frame_extent.height ||
                       state.hudless_format != frame_format;
    if (fresh) {
        scheduler.Finish(); // the old images may still be read
        for (auto& image : state.hudless) {
            image = allocator.CreateImage(VkImageCreateInfo{
                .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                .pNext = nullptr,
                .flags = 0,
                .imageType = VK_IMAGE_TYPE_2D,
                .format = frame_format,
                .extent = {frame_extent.width, frame_extent.height, 1},
                .mipLevels = 1,
                .arrayLayers = 1,
                .samples = VK_SAMPLE_COUNT_1_BIT,
                .tiling = VK_IMAGE_TILING_OPTIMAL,
                .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                .queueFamilyIndexCount = 0,
                .pQueueFamilyIndices = nullptr,
                .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            });
        }
        state.hudless_extent = frame_extent;
        state.hudless_format = frame_format;
    }
    // The scene goes over the game's area only where it is shown 1:1
    const bool one_to_one = scene != VK_NULL_HANDLE &&
                            screen.extent.width == scene_extent.width &&
                            screen.extent.height == scene_extent.height &&
                            screen.offset.x >= 0 && screen.offset.y >= 0 &&
                            screen.offset.x + screen.extent.width <= frame_extent.width &&
                            screen.offset.y + screen.extent.height <= frame_extent.height;
    if (std::exchange(state.logged_hudless, one_to_one) != one_to_one) {
        LOG_INFO(Render_Vulkan,
                 "AMD FSR frame generation: HUD-less input {} ({}x{} frame, game area {}x{})",
                 one_to_one ? "from the scene before the HUD" : "is the frame itself (no 1:1 scene)",
                 frame_extent.width, frame_extent.height, screen.extent.width,
                 screen.extent.height);
    }
    const VkImage target = state.HudlessFor(state.frame_id);
    scheduler.RequestOutsideRenderPassOperationContext();
    scheduler.Record([fresh, images = std::array{*state.hudless[0], *state.hudless[1],
                                                 *state.hudless[2]},
                      target, frame_image, frame_extent, scene = one_to_one ? scene : VK_NULL_HANDLE,
                      screen](vk::CommandBuffer cmdbuf) {
        if (fresh) {
            std::array<VkImageMemoryBarrier, 3> init{};
            for (size_t i = 0; i < init.size(); ++i) {
                init[i] = Barrier(images[i], VK_IMAGE_ASPECT_COLOR_BIT, 0, 0,
                                  VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
            }
            cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                   VK_PIPELINE_STAGE_TRANSFER_BIT, 0, {}, {}, init);
        }
        const VkMemoryBarrier before{
            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .pNext = nullptr,
            .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
        };
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                               0, before);
        constexpr VkImageSubresourceLayers LAYERS{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        const VkImageCopy copy{
            .srcSubresource = LAYERS,
            .srcOffset = {0, 0, 0},
            .dstSubresource = LAYERS,
            .dstOffset = {0, 0, 0},
            .extent = {frame_extent.width, frame_extent.height, 1},
        };
        cmdbuf.CopyImage(frame_image, VK_IMAGE_LAYOUT_GENERAL, target, VK_IMAGE_LAYOUT_GENERAL,
                         copy);
        if (scene != VK_NULL_HANDLE) {
            const VkMemoryBarrier copied{
                .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                .pNext = nullptr,
                .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            };
            cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                   0, copied);
            // Same size: a nearest blit only reorders the channels (RGBA into the frame's BGRA)
            const s32 right = screen.offset.x + static_cast<s32>(screen.extent.width);
            const s32 bottom = screen.offset.y + static_cast<s32>(screen.extent.height);
            const VkImageBlit blit{
                .srcSubresource = LAYERS,
                .srcOffsets = {{0, 0, 0},
                               {static_cast<s32>(screen.extent.width),
                                static_cast<s32>(screen.extent.height), 1}},
                .dstSubresource = LAYERS,
                .dstOffsets = {{screen.offset.x, screen.offset.y, 0}, {right, bottom, 1}},
            };
            cmdbuf.BlitImage(scene, VK_IMAGE_LAYOUT_GENERAL, target, VK_IMAGE_LAYOUT_GENERAL,
                             blit, VK_FILTER_NEAREST);
        }
        const VkMemoryBarrier after{
            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .pNext = nullptr,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT,
        };
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                               0, after);
    });
    state.hudless_ready = true;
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
