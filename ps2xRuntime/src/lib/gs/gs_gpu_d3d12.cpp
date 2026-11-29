// The GS renderer's draws carried out with Direct3D 12: gs_gpu_explicit.h
// over video/d3d12_core.h. The device is the window's.

#include "gs_gpu_internal.h"

#if defined(_WIN32) && !defined(PS2X_GS_NO_GPU)

#include "../video/d3d12_core.h"
#include "gs_gpu_explicit.h"

namespace GSGpu::d3d12
{
    namespace
    {
        struct Api
        {
            using Core = ps2x::d3d12::Core;
            using Context = ps2x::d3d12::Context;
            using Texture = ps2x::d3d12::Texture;
            static Core *core() { return ps2x::d3d12::core(); }
            // Clip space has the first row at the top.
            static constexpr bool kFlipY = true;
        };
    }

    bool Ready()
    {
        return ps2x::d3d12::core() != nullptr;
    }

    std::unique_ptr<Executor> MakeExecutor()
    {
        return std::make_unique<ExplicitExecutor<Api>>();
    }
}

#else

namespace GSGpu::d3d12
{
    bool Ready() { return false; }
    std::unique_ptr<Executor> MakeExecutor() { return nullptr; }
}

#endif
