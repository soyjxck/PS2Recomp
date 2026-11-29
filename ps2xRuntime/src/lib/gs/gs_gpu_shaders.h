#pragma once

// The GS renderer's shaders, written once (gs_gpu_shaders.cpp).
//
// OpenGL compiles the text below as GLSL 3.30 with its uniforms one by one.
// Vulkan has it as SPIR-V and Direct3D as HLSL made from that SPIR-V, both
// with the uniforms in one block (PS2X_BLOCKS): tools/gs_shaders.py makes
// gs_gpu_shaders_spirv.inl and gs_gpu_shaders_hlsl.inl from the same text,
// and is to be run again whenever it changes.

#include <string>

namespace GSGpu::shaders
{
    extern const char *const kPrelude;      // what the rest is written with, per kind of build
    extern const char *const kDrawUniforms; // DrawUniforms of gs_gpu_internal.h
    extern const char *const kDrawVertex;
    extern const char *const kDrawFragment; // with PS2X_FRAME_BLEND: blended by the frame's alpha in the shader
    extern const char *const kFillUniforms; // FillUniforms
    extern const char *const kFillVertex;
    extern const char *const kFillFragment;

    // The text OpenGL compiles: `defines` are lines of #define, or "".
    std::string DrawVertexSource(const char *defines);
    std::string DrawFragmentSource(const char *defines);
    std::string FillVertexSource(const char *defines);
    std::string FillFragmentSource(const char *defines);
}
