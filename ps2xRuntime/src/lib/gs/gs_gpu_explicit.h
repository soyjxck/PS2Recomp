#pragma once

// The GS renderer's draws carried out through Direct3D 12 or Vulkan: one
// Executor (gs_gpu_internal.h) written against what both give in the same
// words (video/gpu_common.h): a Core, its Textures, and a Context that
// records this thread's commands. gs_gpu_d3d12.cpp and gs_gpu_vulkan.cpp
// say which.
//
// A surface's first row is the first row of its texture, as in OpenGL.
// Where the API's clip space has that row at the top instead of the bottom
// (Api::kFlipY: Direct3D), the shaders' y is turned over in what they are
// given (uToClip, uRect), not in them.

#include "gs_gpu_internal.h"
#include "../video/gpu_common.h"

#include <algorithm>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace GSGpu
{
    template <class Api>
    class ExplicitExecutor final : public Executor
    {
        using Core = typename Api::Core;
        using Context = typename Api::Context;
        using Texture = typename Api::Texture;
        using TextureKind = ps2x::gpu::TextureKind;
        using PipelineKey = ps2x::gpu::PipelineKey;

    public:
        bool Start() override
        {
            core = Api::core();
            if (!core || !context.Start(core))
                return false;
            scratchColour = core->MakeTexture(TextureKind::Sampled, kScratchSize, kScratchSize);
            scratchDepth = core->MakeTexture(TextureKind::FloatSampled, kScratchSize, kScratchSize);
            scratchTarget = core->MakeTexture(TextureKind::Colour, kScratchSize, kScratchSize);
            scratchFloat = core->MakeTexture(TextureKind::Float, kScratchSize, kScratchSize);
            return scratchColour && scratchDepth && scratchTarget && scratchFloat;
        }

        void Stop() override
        {
            context.Submit();
            if (core)
                core->WaitForAll();
        }

        void BeginBatch(const Vertex *vertices, size_t count) override
        {
            batchVertices = vertices;
            batchCount = count;
            verticesBound = false;
        }

        void EndBatch() override
        {
            context.Submit();
            verticesBound = false;
            batchVertices = nullptr;
            batchCount = 0;
        }

        void CreateSurface(uint32_t id, const SurfaceInfo &info) override
        {
            if (info.kind == SurfaceKind::Texture)
            {
                surfaces[id] = core->MakeTexture(TextureKind::Sampled, info.pixelsWide(), info.pixelsHigh());
                return;
            }
            Texture made = core->MakeTexture(info.kind == SurfaceKind::Depth ? TextureKind::Depth : TextureKind::Colour, info.pixelsWide(), info.pixelsHigh());
            context.Clear(made, 0.0f, 0.0f, 0.0f, 0.0f);
            surfaces[id] = std::move(made);
        }

        void ResizeSurface(uint32_t id, const SurfaceInfo &old, const SurfaceInfo &now) override
        {
            Texture *held = Find(id);
            if (!held)
                return;
            Texture before = std::move(*held);
            Texture made = core->MakeTexture(before.kind, now.pixelsWide(), now.pixelsHigh());
            context.Clear(made, 0.0f, 0.0f, 0.0f, 0.0f);
            const int width = std::min(old.width, now.width) * old.scaleX, height = std::min(old.height, now.height) * old.scaleY;
            if (made && before && width > 0 && height > 0)
            {
                if (old.kind == SurfaceKind::Depth)
                {
                    // Depth is not everywhere copied in part: drawn across.
                    FillUniforms uniforms;
                    Rect(uniforms, 0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), static_cast<float>(made.width),
                         static_cast<float>(made.height));
                    uniforms.mode = 1;
                    context.Target(nullptr, &made, made.width, made.height);
                    context.Fill(FillKey(ps2x::gpu::TargetNone, true), before, false, &uniforms);
                }
                else
                {
                    context.Copy(made, 0, 0, before, 0, 0, width, height);
                }
            }
            context.Destroy(before);
            *held = std::move(made);
        }

        void ReleaseSurface(uint32_t id) override
        {
            if (Texture *held = Find(id))
            {
                context.Destroy(*held);
                surfaces.erase(id);
            }
        }

        void SetTexture(uint32_t id, int width, int height, bool sameSize, const uint8_t *rgba) override
        {
            Texture *held = Find(id);
            if (!held)
                return;
            if (!sameSize || !*held)
            {
                context.Destroy(*held);
                *held = core->MakeTexture(TextureKind::Sampled, width, height);
            }
            context.Upload(*held, 0, 0, width, height, rgba);
        }

        void Fill(uint32_t id, const SurfaceInfo &info, bool depth, int x, int y, int width, int height, const uint8_t *pixels) override
        {
            Texture *surface = Find(id);
            if (!surface || !*surface)
                return;
            Texture &scratch = depth ? scratchDepth : scratchColour;
            for (int done = 0; done < height; done += kScratchSize)
            {
                const int rows = std::min(height - done, kScratchSize);
                context.Upload(scratch, 0, 0, width, rows, pixels + static_cast<size_t>(done) * width * 4u);
                FillUniforms uniforms;
                // In the game's pixels: the shader's rectangle is of the whole surface.
                Rect(uniforms, static_cast<float>(x), static_cast<float>(y + done), static_cast<float>(width), static_cast<float>(rows),
                     static_cast<float>(info.width), static_cast<float>(info.height));
                uniforms.mode = depth ? 1 : 0;
                context.Target(depth ? nullptr : surface, depth ? surface : nullptr, surface->width, surface->height);
                context.Fill(FillKey(depth ? ps2x::gpu::TargetNone : ps2x::gpu::TargetRgba, depth), scratch, false, &uniforms);
            }
        }

        void CopyFrame(uint32_t colour, int copyWidth, int copyHeight, int left, int top, int right, int bottom) override
        {
            if (!frameCopy || frameCopy.width < copyWidth || frameCopy.height < copyHeight)
            {
                const int width = std::max(frameCopy.width, copyWidth), height = std::max(frameCopy.height, copyHeight);
                context.Destroy(frameCopy);
                frameCopy = core->MakeTexture(TextureKind::Sampled, width, height);
            }
            Texture *surface = Find(colour);
            if (!surface || !*surface || !frameCopy || left >= right || top >= bottom)
                return;
            context.Copy(frameCopy, left, top, *surface, left, top, right - left, bottom - top);
        }

        void Draw(const DrawCall &call) override
        {
            Texture *colour = Find(call.colour);
            Texture *depth = call.depth ? Find(call.depth) : nullptr;
            if (!colour || !*colour || (call.depth && (!depth || !*depth)))
                return;
            Texture *texture = &core->nothing, *frame = &core->nothing;
            if (call.textured)
            {
                Texture *wanted = call.ownTexture ? &frameCopy : Find(call.texture);
                if (wanted && *wanted)
                    texture = wanted;
            }
            if (call.frame && frameCopy)
                frame = &frameCopy;

            // The vertices are copied where the card reads them once for
            // each list that draws them (one, unless something was read
            // in between).
            if (!verticesBound || !context.open)
            {
                context.SetVertices(batchVertices, batchCount * sizeof(Vertex), sizeof(Vertex));
                verticesBound = true;
            }
            context.Target(colour, depth, colour->width, colour->height);
            context.Scissor(call.scissor[0], call.scissor[1], call.scissor[2], call.scissor[3]);

            DrawUniforms uniforms = call.uniforms;
            if (Api::kFlipY)
            {
                uniforms.toClip[1] = -uniforms.toClip[1];
                uniforms.toClip[3] = -uniforms.toClip[3];
            }
            for (int i = 0; i < call.passCount; ++i)
            {
                const DrawPass &pass = call.passes[i];
                PipelineKey key;
                key.program = call.frameBlend ? ps2x::gpu::ProgramDrawFrameBlend : ps2x::gpu::ProgramDraw;
                key.target = ps2x::gpu::TargetRgba;
                key.blendEnable = pass.blend.enable;
                key.blendOp = static_cast<uint8_t>(pass.blend.colourOp);
                key.sourceColour = static_cast<uint8_t>(pass.blend.sourceColour);
                key.destColour = static_cast<uint8_t>(pass.blend.destColour);
                key.sourceAlpha = static_cast<uint8_t>(pass.blend.sourceAlpha);
                key.destAlpha = static_cast<uint8_t>(pass.blend.destAlpha);
                key.writeMask = pass.writeMask;
                key.depth = static_cast<uint8_t>(call.depthTest);
                key.depthWrite = call.depthTest != DepthTest::Off ? pass.writeDepth : 0u;
                uniforms.alphaTest = pass.alphaTest;
                uniforms.output = pass.output;
                uniforms.alphaSplit = pass.alphaSplit;
                uniforms.blendSource[0] = pass.blendSource[0];
                uniforms.blendSource[1] = pass.blendSource[1];
                uniforms.blendDest[0] = pass.blendDest[0];
                uniforms.blendDest[1] = pass.blendDest[1];
                context.DrawTriangles(key, *texture, *frame, call.linear, &uniforms, call.first, call.count);
            }
        }

        void ReadColour(uint32_t id, int x, int y, int width, int height, uint8_t *out, int rowPixels) override
        {
            if (Texture *surface = Find(id))
            {
                context.Read(*surface, x, y, width, height, out, rowPixels);
                verticesBound = false;
            }
        }

        // Drawn into the scratch target at the game's size, filtered, and
        // read from there.
        void ReadBackColour(uint32_t id, const SurfaceInfo &info, int x, int y, int width, int height, uint8_t *out) override
        {
            Texture *surface = Find(id);
            if (!surface || !*surface)
                return;
            for (int done = 0; done < height; done += kScratchSize)
            {
                const int rows = std::min(height - done, kScratchSize);
                FillUniforms uniforms;
                Rect(uniforms, 0.0f, 0.0f, static_cast<float>(width), static_cast<float>(rows), static_cast<float>(kScratchSize),
                     static_cast<float>(kScratchSize));
                uniforms.step[0] = static_cast<float>(info.scaleX);
                uniforms.step[1] = static_cast<float>(info.scaleY);
                uniforms.origin[0] = static_cast<float>(x * info.scaleX);
                uniforms.origin[1] = static_cast<float>((y + done) * info.scaleY);
                uniforms.texel[0] = 1.0f / static_cast<float>(surface->width);
                uniforms.texel[1] = 1.0f / static_cast<float>(surface->height);
                uniforms.mode = 2;
                context.Target(&scratchTarget, nullptr, kScratchSize, kScratchSize);
                context.Fill(FillKey(ps2x::gpu::TargetRgba, false), *surface, true, &uniforms);
                context.Read(scratchTarget, 0, 0, width, rows, out + static_cast<size_t>(done) * width * 4u, width);
            }
            verticesBound = false;
        }

        // The texel in the middle of each of the game's pixels, drawn into
        // the scratch of floats and read from there.
        void ReadBackDepth(uint32_t id, const SurfaceInfo &info, int x, int y, int width, int height, float *out) override
        {
            Texture *surface = Find(id);
            if (!surface || !*surface)
                return;
            for (int done = 0; done < height; done += kScratchSize)
            {
                const int rows = std::min(height - done, kScratchSize);
                FillUniforms uniforms;
                Rect(uniforms, 0.0f, 0.0f, static_cast<float>(width), static_cast<float>(rows), static_cast<float>(kScratchSize),
                     static_cast<float>(kScratchSize));
                uniforms.step[0] = static_cast<float>(info.scaleX);
                uniforms.step[1] = static_cast<float>(info.scaleY);
                uniforms.origin[0] = static_cast<float>(x * info.scaleX + info.scaleX / 2);
                uniforms.origin[1] = static_cast<float>((y + done) * info.scaleY + info.scaleY / 2);
                uniforms.mode = 0;
                context.Target(&scratchFloat, nullptr, kScratchSize, kScratchSize);
                context.Fill(FillKey(ps2x::gpu::TargetFloat, false), *surface, false, &uniforms);
                context.Read(scratchFloat, 0, 0, width, rows, reinterpret_cast<uint8_t *>(out) + static_cast<size_t>(done) * width * 4u, width);
            }
            verticesBound = false;
        }

        // Part of a surface copied to the picture the window draws next.
        // (Its alpha is left as the game has it: the window draws it
        // opaque, and a picture read for a file is made so.) The window's
        // thread takes pictures under the same lock, and both have what
        // they recorded of one on its way before they let go of it.
        void Show(uint32_t id, int x, int y, int across, int down, uint32_t width, uint32_t height) override
        {
            Texture *surface = Find(id);
            std::lock_guard<std::mutex> lock(core->showMutex);
            const int next = core->shownLatest == 0 ? 1 : 0;
            Texture &target = core->shown[next];
            if (!target || target.width != static_cast<int>(width) || target.height != static_cast<int>(height))
            {
                context.Destroy(target);
                target = core->MakeTexture(TextureKind::Colour, static_cast<int>(width), static_cast<int>(height));
            }
            if (!target)
                return;
            const bool has = surface && *surface && across > 0 && down > 0;
            if (!has || across < static_cast<int>(width) || down < static_cast<int>(height))
                context.Clear(target, 0.0f, 0.0f, 0.0f, 1.0f);
            if (has)
                context.Copy(target, 0, 0, *surface, x, y, across, down);
            context.Begin();
            context.MakeSampled(target);
            context.Submit();
            verticesBound = false;
            core->shownLatest = next;
            PublishShown(static_cast<uint32_t>(next) + 1u, width, height);
        }

    private:
        Core *core = nullptr;
        Context context;
        std::unordered_map<uint32_t, Texture> surfaces;
        Texture scratchColour, scratchDepth; // pixels on their way into a surface
        Texture scratchTarget, scratchFloat; // pixels on their way out, at the game's size
        Texture frameCopy;

        // The batch's vertices: where they are, and whether the list being
        // recorded has been told.
        const Vertex *batchVertices = nullptr;
        size_t batchCount = 0;
        bool verticesBound = false;

        Texture *Find(uint32_t id)
        {
            const auto found = surfaces.find(id);
            return found != surfaces.end() ? &found->second : nullptr;
        }

        static PipelineKey FillKey(uint8_t target, bool depth)
        {
            PipelineKey key;
            key.program = ps2x::gpu::ProgramFill;
            key.target = target;
            key.depth = depth ? 1u : 0u;
            key.depthWrite = depth ? 1u : 0u;
            return key;
        }

        // The fill shader's rectangle: `width` by `height` at (x, y) of a
        // target `wide` by `high`, one source texel to a pixel from the
        // source's first corner.
        static void Rect(FillUniforms &uniforms, float x, float y, float width, float height, float wide, float high)
        {
            const float turn = Api::kFlipY ? -1.0f : 1.0f;
            uniforms.rect[0] = 2.0f * x / wide - 1.0f;
            uniforms.rect[1] = turn * (2.0f * y / high - 1.0f);
            uniforms.rect[2] = 2.0f * (x + width) / wide - 1.0f;
            uniforms.rect[3] = turn * (2.0f * (y + height) / high - 1.0f);
            uniforms.size[0] = width;
            uniforms.size[1] = height;
            uniforms.step[0] = uniforms.step[1] = 1.0f;
        }
    };
}
