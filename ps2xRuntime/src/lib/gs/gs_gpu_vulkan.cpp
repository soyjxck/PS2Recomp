// The GS renderer's draws carried out with Vulkan: gs_gpu_explicit.h over
// video/vulkan_core.h. The device is the window's.

#include "gs_gpu_internal.h"

#if defined(PS2X_VIDEO_VULKAN) && !defined(PS2X_GS_NO_GPU)

#include "../video/vulkan_core.h"
#include "gs_gpu_explicit.h"

namespace GSGpu::vulkan
{
    namespace
    {
        struct Api
        {
            using Core = ps2x::vulkan::Core;
            using Context = ps2x::vulkan::Context;
            using Texture = ps2x::vulkan::Texture;
            static Core *core() { return ps2x::vulkan::core(); }
            // Clip space has the first row at -1, as the surfaces do.
            static constexpr bool kFlipY = false;
        };
    }

    bool Ready()
    {
        return ps2x::vulkan::core() != nullptr;
    }

    std::unique_ptr<Executor> MakeExecutor()
    {
        return std::make_unique<ExplicitExecutor<Api>>();
    }
}

#else

namespace GSGpu::vulkan
{
    bool Ready() { return false; }
    std::unique_ptr<Executor> MakeExecutor() { return nullptr; }
}

#endif
