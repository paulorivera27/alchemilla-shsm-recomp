// SPDX-License-Identifier: GPL-3.0-or-later
#include "graphics_start.hpp"

#include "app_paths.h"

#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_surface.h>
#include <SDL3/SDL_video.h>
#include <aurora/input.hpp>
#include <aurora/rmlui.hpp>
#include <webgpu/egl_procs.hpp>
#include <webgpu/webgpu_cpp.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace launcher {

namespace {

constexpr std::uint64_t kLongestProbe = 5'000'000'000;
constexpr const char* kEglPlatform = "EGL_PLATFORM";

/** What draws with a graphics system here: nothing, the processor or a graphics card, from worst to best. */
enum class Renderer { None, Software, Card };

/** What was found for each graphics system; OpenGL is only looked for when it matters. */
struct Detected {
    Renderer vulkan = Renderer::None;
    Renderer opengl = Renderer::None;
};

Detected g_detected;

/** Returns whether the adapter draws on the processor. OpenGL names its software drivers only in the device name. */
bool is_software(const wgpu::Adapter& adapter) {
    wgpu::AdapterInfo info;
    adapter.GetInfo(&info);
    const std::string_view device = info.device;
    constexpr std::array<std::string_view, 3> names{"llvmpipe", "softpipe", "SwiftShader"};
    return info.adapterType == wgpu::AdapterType::CPU || std::any_of(names.begin(), names.end(), [&](auto name) {
               return device.find(name) != std::string_view::npos;
           });
}

/** Returns whether the adapter gives a device with the storage buffers Aurora's shaders read vertices from. */
bool gives_device(const wgpu::Instance& instance, const wgpu::Adapter& adapter) {
    wgpu::CompatibilityModeLimits stages;
    stages.maxStorageBuffersInVertexStage = 2;
    stages.maxStorageBuffersInFragmentStage = 2;
    wgpu::Limits limits;
    limits.nextInChain = &stages;
    limits.maxStorageBuffersPerShaderStage = 2;
    wgpu::DeviceDescriptor descriptor;
    descriptor.requiredLimits = &limits;
    descriptor.SetDeviceLostCallback(wgpu::CallbackMode::AllowSpontaneous,
                                     [](const wgpu::Device&, wgpu::DeviceLostReason, wgpu::StringView) {});
    wgpu::Device device;
    const wgpu::Future future =
        adapter.RequestDevice(&descriptor, wgpu::CallbackMode::WaitAnyOnly,
                              [&device](wgpu::RequestDeviceStatus status, wgpu::Device made, wgpu::StringView) {
                                  if (status == wgpu::RequestDeviceStatus::Success)
                                      device = std::move(made);
                              });
    const bool made = instance.WaitAny(future, kLongestProbe) == wgpu::WaitStatus::Success && device;
    if (made)
        device.Destroy();
    return made;
}

/** Tries a graphics system without a window. */
Renderer probe(wgpu::BackendType type) {
    constexpr std::array features{wgpu::InstanceFeatureName::TimedWaitAny};
    const wgpu::InstanceDescriptor descriptor{
        .requiredFeatureCount = features.size(),
        .requiredFeatures = features.data(),
    };
    const wgpu::Instance instance = wgpu::CreateInstance(&descriptor);
    if (!instance)
        return Renderer::None;
    dawn::native::opengl::RequestAdapterOptionsGetGLProc egl;
    egl.getProc = type == wgpu::BackendType::OpenGLES ? aurora::webgpu::egl_loader() : nullptr;
    egl.display = nullptr;
    const wgpu::RequestAdapterOptions options{
        .nextInChain = egl.getProc ? &egl : nullptr,
        .featureLevel = wgpu::FeatureLevel::Compatibility,
        .powerPreference = wgpu::PowerPreference::HighPerformance,
        .backendType = type,
    };
    wgpu::Adapter adapter;
    const wgpu::Future future =
        instance.RequestAdapter(&options, wgpu::CallbackMode::WaitAnyOnly,
                                [&adapter](wgpu::RequestAdapterStatus status, wgpu::Adapter found, wgpu::StringView) {
                                    if (status == wgpu::RequestAdapterStatus::Success)
                                        adapter = std::move(found);
                                });
    if (instance.WaitAny(future, kLongestProbe) != wgpu::WaitStatus::Success || !adapter ||
        !gives_device(instance, adapter))
        return Renderer::None;
    return is_software(adapter) ? Renderer::Software : Renderer::Card;
}

/** Tries OpenGL on X11, the only place it can draw; EGL's platform is left as it was. */
Renderer probe_opengl() {
    const char* set = std::getenv(kEglPlatform);
    const std::optional<std::string> before = set ? std::optional<std::string>(set) : std::nullopt;
    setenv(kEglPlatform, "x11", 1);
    const Renderer found = probe(wgpu::BackendType::OpenGLES);
    if (before)
        setenv(kEglPlatform, before->c_str(), 1);
    else
        unsetenv(kEglPlatform);
    return found;
}

/** Sets SDL and EGL to X11; returns false, with SDL's own choice restored, when there is no X11 display. */
bool use_x11() {
    SDL_SetHintWithPriority(SDL_HINT_VIDEO_DRIVER, "x11", SDL_HINT_OVERRIDE);
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
        return false;
    }
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    setenv(kEglPlatform, "x11", 1);
    return true;
}

/** Returns whether the backend Aurora started with shows pictures in the window it opened. */
bool shows_pictures(AuroraBackend backend) {
    if (backend == BACKEND_OPENGLES) {
        const char* driver = SDL_GetCurrentVideoDriver();
        return driver && std::string_view(driver) == "x11";
    }
    return backend != BACKEND_NULL;
}

/** Hands the keyboard, mouse and touch input that Aurora's own windows leave to the pages. */
void send_input_to_pages() {
    [[maybe_unused]] const aurora::input::LayerId layer = aurora::input::register_layer({
        .label = "pages",
        .priority = aurora::input::kRmlUiLayerPriority,
        .onEvent =
            [](const aurora::input::InputEvent& event, void*) {
                aurora::rmlui::process_input(event);
                return aurora::input::EventResult::Pass;
            },
    });
}

/** Gives the window its title and the logo. Without the file or the system's support it keeps the default icon. */
void set_title_and_icon(SDL_Window* window) {
    SDL_SetWindowTitle(window, "Alchemilla: an SHSM recompilation");
    SDL_Surface* icon = SDL_LoadPNG((std::string(app_paths()->resources) + "/launcher/ui/logo.png").c_str());
    if (!icon)
        return;
    SDL_SetWindowIcon(window, icon);
    SDL_DestroySurface(icon);
}

} // namespace

AuroraBackend graphics_choice(const char* name) {
    const std::string_view choice = name ? name : "";
    if (choice.empty() || choice == "auto")
        return BACKEND_AUTO;
    if (choice == "vulkan")
        return BACKEND_VULKAN;
    if (choice == "opengl")
        return BACKEND_OPENGLES;
    if (choice == "null")
        return BACKEND_NULL;
    std::fprintf(stderr, "[gx] unknown ALCHEMILLA_GX_BACKEND \"%s\", using auto\n", name);
    return BACKEND_AUTO;
}

std::vector<std::string_view> detected_graphics() {
    std::vector<std::string_view> values{"auto"};
    if (g_detected.vulkan != Renderer::None)
        values.push_back("vulkan");
    if (g_detected.opengl != Renderer::None)
        values.push_back("opengl");
    return values;
}

std::optional<AuroraInfo> start_graphics(AuroraConfig& config, AuroraBackend wanted) {
    config.desiredBackend = wanted;
    if (wanted != BACKEND_NULL) {
        g_detected.vulkan = probe(wgpu::BackendType::Vulkan);
        const bool vulkan = g_detected.vulkan != Renderer::None;
        if (config.enableRmlUi || wanted == BACKEND_OPENGLES || g_detected.vulkan != Renderer::Card)
            g_detected.opengl = probe_opengl();
        const bool prefer_opengl =
            wanted == BACKEND_OPENGLES || !vulkan || (wanted == BACKEND_AUTO && g_detected.opengl > g_detected.vulkan);
        const bool opengl = prefer_opengl && g_detected.opengl != Renderer::None && use_x11();
        if (!vulkan && !opengl)
            return std::nullopt;
        config.desiredBackend = opengl ? BACKEND_OPENGLES : BACKEND_VULKAN;
        if (wanted == BACKEND_VULKAN && opengl)
            std::fprintf(stderr, "[gx] Vulkan does not work here, using OpenGL\n");
        if (wanted == BACKEND_OPENGLES && !opengl)
            std::fprintf(stderr, "[gx] OpenGL does not work here (it needs X11 or Xwayland), using Vulkan\n");
    }
    char name[] = "alchemilla";
    char* arguments[] = {name, nullptr};
    const AuroraInfo info = aurora_initialize(1, arguments, &config);
    if (info.window && (wanted == BACKEND_NULL || shows_pictures(info.backend))) {
        SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "1");
        SDL_SetHint(SDL_HINT_QUIT_ON_LAST_WINDOW_CLOSE, "0");
        set_title_and_icon(info.window);
        if (config.enableRmlUi)
            send_input_to_pages();
        return info;
    }
    if (info.window)
        aurora_shutdown();
    return std::nullopt;
}

} // namespace launcher
