// The GS renderer's draws carried out with Vulkan: see gs_gpu_internal.h.

#include "gs_gpu_internal.h"

#if !defined(PS2X_VIDEO_VULKAN) || defined(PS2X_GS_NO_GPU)

namespace GSGpu::vulkan
{
    bool Ready() { return false; }
    std::unique_ptr<Executor> MakeExecutor() { return nullptr; }
}

#endif
