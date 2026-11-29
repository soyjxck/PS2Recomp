#pragma once

// What Direct3D 12 (d3d12_core.h) and Vulkan (vulkan_core.h) are asked in
// the same words: the kinds of texture there are and what a pipeline is
// made of. Each has a Core (the device), a Texture and a Context (a
// thread's commands) with the same members, so that what draws through
// them is written once (gs/gs_gpu_explicit.h).

#include <cstdint>

namespace ps2x::gpu
{
    enum class TextureKind : uint8_t
    {
        Sampled,      // RGBA8, uploaded
        Colour,       // RGBA8, drawn into and sampled
        Depth,        // 32-bit float depth, drawn into and sampled
        Float,        // one 32-bit float, drawn into and sampled
        FloatSampled, // one 32-bit float, uploaded
    };

    enum : uint8_t
    {
        ProgramDraw,
        ProgramDrawFrameBlend,
        ProgramFill,
    };

    enum : uint8_t
    {
        TargetNone,   // depth only
        TargetRgba,   // a surface
        TargetFloat,  // the float scratch
        TargetWindow, // the swap chain
    };

    // The blend numbers are GSGpu's (gs_gpu_internal.h): BlendOp and
    // BlendFactor.
    struct PipelineKey
    {
        uint8_t program = ProgramDraw;
        uint8_t target = TargetRgba;
        uint8_t blendEnable = 0, blendOp = 0;
        uint8_t sourceColour = 1, destColour = 0, sourceAlpha = 1, destAlpha = 0;
        uint8_t writeMask = 15;
        uint8_t depth = 0; // 0 no depth buffer, 1 always, 2 greater or equal, 3 greater
        uint8_t depthWrite = 0;

        uint64_t Packed() const
        {
            return static_cast<uint64_t>(program) | (static_cast<uint64_t>(target) << 4) | (static_cast<uint64_t>(blendEnable) << 8) |
                   (static_cast<uint64_t>(blendOp) << 12) | (static_cast<uint64_t>(sourceColour) << 16) |
                   (static_cast<uint64_t>(destColour) << 20) | (static_cast<uint64_t>(sourceAlpha) << 24) |
                   (static_cast<uint64_t>(destAlpha) << 28) | (static_cast<uint64_t>(writeMask) << 32) | (static_cast<uint64_t>(depth) << 36) |
                   (static_cast<uint64_t>(depthWrite) << 40);
        }
    };
}
