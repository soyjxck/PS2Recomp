// The GS renderer's draws carried out with Direct3D 12: see
// gs_gpu_internal.h, and video/d3d12_core.h for the device, which is the
// window's.
//
// A surface's first row is the first row of its texture, as in OpenGL and
// Vulkan; Direct3D's clip space has that row at the top, so the shaders'
// y is turned over in what they are given (uToClip, uRect), not in them.

#include "gs_gpu_internal.h"

#if defined(_WIN32) && !defined(PS2X_GS_NO_GPU)

#include "../video/d3d12_core.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <unordered_map>

namespace GSGpu::d3d12
{
    namespace
    {
        using namespace ps2x::d3d12;

        class D3D12Executor final : public Executor
        {
        public:
            bool Start() override;
            void Stop() override;
            void BeginBatch(const Vertex *vertices, size_t count) override;
            void EndBatch() override;
            void CreateSurface(uint32_t id, const SurfaceInfo &info) override;
            void ResizeSurface(uint32_t id, const SurfaceInfo &from, const SurfaceInfo &to) override;
            void ReleaseSurface(uint32_t id) override;
            void SetTexture(uint32_t id, int width, int height, bool sameSize, const uint8_t *rgba) override;
            void Fill(uint32_t id, const SurfaceInfo &info, bool depth, int x, int y, int width, int height, const uint8_t *pixels) override;
            void CopyFrame(uint32_t colour, int copyWidth, int copyHeight, int left, int top, int right, int bottom) override;
            void Draw(const DrawCall &call) override;
            void ReadColour(uint32_t id, int x, int y, int width, int height, uint8_t *out, int rowPixels) override;
            void ReadBackColour(uint32_t id, const SurfaceInfo &info, int x, int y, int width, int height, uint8_t *out) override;
            void ReadBackDepth(uint32_t id, const SurfaceInfo &info, int x, int y, int width, int height, float *out) override;
            void Show(uint32_t id, int x, int y, int across, int down, uint32_t width, uint32_t height) override;

        private:
            Core *core = nullptr;
            Context context;
            std::unordered_map<uint32_t, Texture> surfaces;
            Texture scratchColour, scratchDepth; // pixels on their way into a surface
            Texture scratchTarget, scratchFloat; // pixels on their way out, at the game's size
            Texture frameCopy;

            // The batch's vertices: where they are, and whether the list
            // being recorded has been told.
            const Vertex *batchVertices = nullptr;
            size_t batchCount = 0;
            bool verticesBound = false;

            Texture *Find(uint32_t id)
            {
                const auto found = surfaces.find(id);
                return found != surfaces.end() ? &found->second : nullptr;
            }
            void BindVertices();
            void Clear(Texture &texture);
            static PipelineKey FillKey(uint8_t target, bool depth)
            {
                PipelineKey key;
                key.program = ProgramFill;
                key.target = target;
                key.depth = depth ? 1u : 0u;
                key.depthWrite = depth ? 1u : 0u;
                return key;
            }
        };

        bool D3D12Executor::Start()
        {
            core = ps2x::d3d12::core();
            if (!core || !context.Start(core))
                return false;
            scratchColour = core->MakeTexture(TextureKind::Sampled, kScratchSize, kScratchSize);
            scratchDepth = core->MakeTexture(TextureKind::FloatSampled, kScratchSize, kScratchSize);
            scratchTarget = core->MakeTexture(TextureKind::Colour, kScratchSize, kScratchSize);
            scratchFloat = core->MakeTexture(TextureKind::Float, kScratchSize, kScratchSize);
            return scratchColour && scratchDepth && scratchTarget && scratchFloat;
        }

        void D3D12Executor::Stop()
        {
            context.Submit();
            if (core)
                core->WaitForAll();
        }

        void D3D12Executor::BeginBatch(const Vertex *vertices, size_t count)
        {
            batchVertices = vertices;
            batchCount = count;
            verticesBound = false;
        }

        void D3D12Executor::EndBatch()
        {
            context.Submit();
            verticesBound = false;
            batchVertices = nullptr;
            batchCount = 0;
        }

        // The vertices are copied where the card reads them once for each
        // list that draws them (one, unless something was read in between).
        void D3D12Executor::BindVertices()
        {
            if (verticesBound && context.open)
                return;
            context.Begin();
            const size_t bytes = batchCount * sizeof(Vertex);
            const Context::Span span = context.Allocate(std::max<size_t>(bytes, 4u), 4u);
            std::memcpy(span.cpu, batchVertices, bytes);
            D3D12_VERTEX_BUFFER_VIEW view{};
            view.BufferLocation = span.gpu;
            view.SizeInBytes = static_cast<UINT>(bytes);
            view.StrideInBytes = sizeof(Vertex);
            context.list->IASetVertexBuffers(0, 1, &view);
            verticesBound = true;
        }

        void D3D12Executor::Clear(Texture &texture)
        {
            context.Begin();
            if (texture.kind == TextureKind::Depth)
            {
                context.Transition(texture, D3D12_RESOURCE_STATE_DEPTH_WRITE);
                context.list->ClearDepthStencilView(core->depthHeap.Cpu(texture.target), D3D12_CLEAR_FLAG_DEPTH, 0.0f, 0, 0, nullptr);
            }
            else
            {
                context.Transition(texture, D3D12_RESOURCE_STATE_RENDER_TARGET);
                const float nothing[4] = {0.0f, 0.0f, 0.0f, 0.0f};
                context.list->ClearRenderTargetView(core->targetHeap.Cpu(texture.target), nothing, 0, nullptr);
            }
        }

        void D3D12Executor::CreateSurface(uint32_t id, const SurfaceInfo &info)
        {
            if (info.kind == SurfaceKind::Texture)
            {
                surfaces[id] = core->MakeTexture(TextureKind::Sampled, info.pixelsWide(), info.pixelsHigh());
                return;
            }
            Texture made = core->MakeTexture(info.kind == SurfaceKind::Depth ? TextureKind::Depth : TextureKind::Colour, info.pixelsWide(), info.pixelsHigh());
            if (made)
                Clear(made);
            surfaces[id] = std::move(made);
        }

        void D3D12Executor::ResizeSurface(uint32_t id, const SurfaceInfo &old, const SurfaceInfo &now)
        {
            Texture *held = Find(id);
            if (!held)
                return;
            Texture before = std::move(*held);
            const bool depth = old.kind == SurfaceKind::Depth;
            Texture made = core->MakeTexture(before.kind, now.pixelsWide(), now.pixelsHigh());
            if (made)
                Clear(made);
            const int width = std::min(old.width, now.width) * old.scaleX, height = std::min(old.height, now.height) * old.scaleY;
            if (made && before && width > 0 && height > 0)
            {
                if (depth)
                {
                    // Depth is copied whole or not at all: drawn across instead.
                    FillUniforms uniforms;
                    uniforms.rect[0] = -1.0f;
                    uniforms.rect[1] = 1.0f;
                    uniforms.rect[2] = 2.0f * static_cast<float>(width) / static_cast<float>(made.width) - 1.0f;
                    uniforms.rect[3] = 1.0f - 2.0f * static_cast<float>(height) / static_cast<float>(made.height);
                    uniforms.size[0] = static_cast<float>(width);
                    uniforms.size[1] = static_cast<float>(height);
                    uniforms.step[0] = uniforms.step[1] = 1.0f;
                    uniforms.mode = 1;
                    context.Transition(before, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                    context.Target(nullptr, &made, made.width, made.height);
                    context.Fill(FillKey(TargetNone, true), before, false, &uniforms);
                }
                else
                {
                    context.Transition(before, D3D12_RESOURCE_STATE_COPY_SOURCE);
                    context.Transition(made, D3D12_RESOURCE_STATE_COPY_DEST);
                    D3D12_TEXTURE_COPY_LOCATION to{}, from{};
                    to.pResource = made.resource.Get();
                    from.pResource = before.resource.Get();
                    const D3D12_BOX box{0u, 0u, 0u, static_cast<UINT>(width), static_cast<UINT>(height), 1u};
                    context.list->CopyTextureRegion(&to, 0, 0, 0, &from, &box);
                }
            }
            context.Destroy(before);
            *held = std::move(made);
        }

        void D3D12Executor::ReleaseSurface(uint32_t id)
        {
            if (Texture *held = Find(id))
            {
                context.Destroy(*held);
                surfaces.erase(id);
            }
        }

        void D3D12Executor::SetTexture(uint32_t id, int width, int height, bool sameSize, const uint8_t *rgba)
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

        void D3D12Executor::Fill(uint32_t id, const SurfaceInfo &info, bool depth, int x, int y, int width, int height, const uint8_t *pixels)
        {
            Texture *surface = Find(id);
            if (!surface || !*surface)
                return;
            Texture &scratch = depth ? scratchDepth : scratchColour;
            const float toClipX = 2.0f / static_cast<float>(info.width), toClipY = 2.0f / static_cast<float>(info.height);
            for (int done = 0; done < height; done += kScratchSize)
            {
                const int rows = std::min(height - done, kScratchSize);
                context.Upload(scratch, 0, 0, width, rows, pixels + static_cast<size_t>(done) * width * 4u);
                FillUniforms uniforms;
                uniforms.rect[0] = static_cast<float>(x) * toClipX - 1.0f;
                uniforms.rect[1] = 1.0f - static_cast<float>(y + done) * toClipY;
                uniforms.rect[2] = static_cast<float>(x + width) * toClipX - 1.0f;
                uniforms.rect[3] = 1.0f - static_cast<float>(y + done + rows) * toClipY;
                uniforms.size[0] = static_cast<float>(width);
                uniforms.size[1] = static_cast<float>(rows);
                uniforms.step[0] = uniforms.step[1] = 1.0f;
                uniforms.mode = depth ? 1 : 0;
                context.Transition(scratch, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                context.Target(depth ? nullptr : surface, depth ? surface : nullptr, surface->width, surface->height);
                context.Fill(FillKey(depth ? TargetNone : TargetRgba, depth), scratch, false, &uniforms);
            }
        }

        void D3D12Executor::CopyFrame(uint32_t colour, int copyWidth, int copyHeight, int left, int top, int right, int bottom)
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
            context.Begin();
            context.Transition(*surface, D3D12_RESOURCE_STATE_COPY_SOURCE);
            context.Transition(frameCopy, D3D12_RESOURCE_STATE_COPY_DEST);
            D3D12_TEXTURE_COPY_LOCATION to{}, from{};
            to.pResource = frameCopy.resource.Get();
            from.pResource = surface->resource.Get();
            const D3D12_BOX box{static_cast<UINT>(left), static_cast<UINT>(top), 0u, static_cast<UINT>(right), static_cast<UINT>(bottom), 1u};
            context.list->CopyTextureRegion(&to, static_cast<UINT>(left), static_cast<UINT>(top), 0, &from, &box);
        }

        void D3D12Executor::Draw(const DrawCall &call)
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

            BindVertices();
            context.Transition(*texture, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            context.Transition(*frame, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            context.Target(colour, depth, colour->width, colour->height);
            context.Scissor(call.scissor[0], call.scissor[1], call.scissor[2], call.scissor[3]);
            ID3D12GraphicsCommandList *list = context.list.Get();
            list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            list->SetGraphicsRootDescriptorTable(1, core->shaderHeap.Gpu(texture->srv));
            list->SetGraphicsRootDescriptorTable(2, core->shaderHeap.Gpu(frame->srv));
            list->SetGraphicsRootDescriptorTable(3, core->Sampler(call.linear));

            DrawUniforms uniforms = call.uniforms;
            uniforms.toClip[1] = -uniforms.toClip[1];
            uniforms.toClip[3] = -uniforms.toClip[3];
            for (int i = 0; i < call.passCount; ++i)
            {
                const DrawPass &pass = call.passes[i];
                PipelineKey key;
                key.program = call.frameBlend ? ProgramDrawFrameBlend : ProgramDraw;
                key.target = TargetRgba;
                key.blendEnable = pass.blend.enable;
                key.blendOp = static_cast<uint8_t>(pass.blend.colourOp);
                key.sourceColour = static_cast<uint8_t>(pass.blend.sourceColour);
                key.destColour = static_cast<uint8_t>(pass.blend.destColour);
                key.sourceAlpha = static_cast<uint8_t>(pass.blend.sourceAlpha);
                key.destAlpha = static_cast<uint8_t>(pass.blend.destAlpha);
                key.writeMask = pass.writeMask;
                key.depth = static_cast<uint8_t>(call.depthTest);
                key.depthWrite = call.depthTest != DepthTest::Off ? pass.writeDepth : 0u;
                ID3D12PipelineState *state = core->Pipeline(key);
                if (!state)
                    continue;
                uniforms.alphaTest = pass.alphaTest;
                uniforms.output = pass.output;
                uniforms.alphaSplit = pass.alphaSplit;
                uniforms.blendSource[0] = pass.blendSource[0];
                uniforms.blendSource[1] = pass.blendSource[1];
                uniforms.blendDest[0] = pass.blendDest[0];
                uniforms.blendDest[1] = pass.blendDest[1];
                const Context::Span span = context.Allocate(256, D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
                std::memcpy(span.cpu, &uniforms, sizeof(uniforms));
                list->SetPipelineState(state);
                list->SetGraphicsRootConstantBufferView(0, span.gpu);
                list->DrawInstanced(static_cast<UINT>(call.count), 1, static_cast<UINT>(call.first), 0);
            }
        }

        void D3D12Executor::ReadColour(uint32_t id, int x, int y, int width, int height, uint8_t *out, int rowPixels)
        {
            if (Texture *surface = Find(id))
            {
                context.Read(*surface, x, y, width, height, out, rowPixels);
                verticesBound = false;
            }
        }

        // Drawn into the scratch target at the game's size, filtered, and
        // read from there.
        void D3D12Executor::ReadBackColour(uint32_t id, const SurfaceInfo &info, int x, int y, int width, int height, uint8_t *out)
        {
            Texture *surface = Find(id);
            if (!surface || !*surface)
                return;
            for (int done = 0; done < height; done += kScratchSize)
            {
                const int rows = std::min(height - done, kScratchSize);
                FillUniforms uniforms;
                uniforms.rect[0] = -1.0f;
                uniforms.rect[1] = 1.0f;
                uniforms.rect[2] = 2.0f * static_cast<float>(width) / static_cast<float>(kScratchSize) - 1.0f;
                uniforms.rect[3] = 1.0f - 2.0f * static_cast<float>(rows) / static_cast<float>(kScratchSize);
                uniforms.size[0] = static_cast<float>(width);
                uniforms.size[1] = static_cast<float>(rows);
                uniforms.step[0] = static_cast<float>(info.scaleX);
                uniforms.step[1] = static_cast<float>(info.scaleY);
                uniforms.origin[0] = static_cast<float>(x * info.scaleX);
                uniforms.origin[1] = static_cast<float>((y + done) * info.scaleY);
                uniforms.texel[0] = 1.0f / static_cast<float>(surface->width);
                uniforms.texel[1] = 1.0f / static_cast<float>(surface->height);
                uniforms.mode = 2;
                context.Begin();
                context.Transition(*surface, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                context.Target(&scratchTarget, nullptr, kScratchSize, kScratchSize);
                context.Fill(FillKey(TargetRgba, false), *surface, true, &uniforms);
                context.Read(scratchTarget, 0, 0, width, rows, out + static_cast<size_t>(done) * width * 4u, width);
            }
            verticesBound = false;
        }

        // The texel in the middle of each of the game's pixels, drawn into
        // the scratch of floats and read from there.
        void D3D12Executor::ReadBackDepth(uint32_t id, const SurfaceInfo &info, int x, int y, int width, int height, float *out)
        {
            Texture *surface = Find(id);
            if (!surface || !*surface)
                return;
            for (int done = 0; done < height; done += kScratchSize)
            {
                const int rows = std::min(height - done, kScratchSize);
                FillUniforms uniforms;
                uniforms.rect[0] = -1.0f;
                uniforms.rect[1] = 1.0f;
                uniforms.rect[2] = 2.0f * static_cast<float>(width) / static_cast<float>(kScratchSize) - 1.0f;
                uniforms.rect[3] = 1.0f - 2.0f * static_cast<float>(rows) / static_cast<float>(kScratchSize);
                uniforms.size[0] = static_cast<float>(width);
                uniforms.size[1] = static_cast<float>(rows);
                uniforms.step[0] = static_cast<float>(info.scaleX);
                uniforms.step[1] = static_cast<float>(info.scaleY);
                uniforms.origin[0] = static_cast<float>(x * info.scaleX + info.scaleX / 2);
                uniforms.origin[1] = static_cast<float>((y + done) * info.scaleY + info.scaleY / 2);
                uniforms.mode = 0;
                context.Begin();
                context.Transition(*surface, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                context.Target(&scratchFloat, nullptr, kScratchSize, kScratchSize);
                context.Fill(FillKey(TargetFloat, false), *surface, false, &uniforms);
                context.Read(scratchFloat, 0, 0, width, rows, reinterpret_cast<uint8_t *>(out) + static_cast<size_t>(done) * width * 4u, width);
            }
            verticesBound = false;
        }

        // Part of a surface copied to the picture the window draws next.
        // (Its alpha is left as the game has it: the window draws it
        // opaque, and a picture read for a file is made so.)
        void D3D12Executor::Show(uint32_t id, int x, int y, int across, int down, uint32_t width, uint32_t height)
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
            context.Begin();
            if (across < static_cast<int>(width) || down < static_cast<int>(height) || !surface || !*surface)
            {
                context.Transition(target, D3D12_RESOURCE_STATE_RENDER_TARGET);
                const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
                context.list->ClearRenderTargetView(core->targetHeap.Cpu(target.target), black, 0, nullptr);
            }
            if (surface && *surface && across > 0 && down > 0)
            {
                context.Transition(*surface, D3D12_RESOURCE_STATE_COPY_SOURCE);
                context.Transition(target, D3D12_RESOURCE_STATE_COPY_DEST);
                D3D12_TEXTURE_COPY_LOCATION to{}, from{};
                to.pResource = target.resource.Get();
                from.pResource = surface->resource.Get();
                const D3D12_BOX box{static_cast<UINT>(x), static_cast<UINT>(y), 0u, static_cast<UINT>(x + across), static_cast<UINT>(y + down), 1u};
                context.list->CopyTextureRegion(&to, 0, 0, 0, &from, &box);
            }
            context.Transition(target, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            context.Submit();
            verticesBound = false;
            core->shownLatest = next;
            PublishShown(static_cast<uint32_t>(next) + 1u, width, height);
        }
    }

    bool Ready()
    {
        return ps2x::d3d12::core() != nullptr;
    }

    std::unique_ptr<Executor> MakeExecutor()
    {
        return std::make_unique<D3D12Executor>();
    }
}

#else

namespace GSGpu::d3d12
{
    bool Ready() { return false; }
    std::unique_ptr<Executor> MakeExecutor() { return nullptr; }
}

#endif
