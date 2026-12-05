// The window drawn with Direct3D 12: see ps2_video.h and d3d12_core.h.

#include "video_internal.h"

#if defined(_WIN32)

#include "d3d12_core.h"
#include "../gs/gs_gpu_internal.h"

#include <cstdio>
#include <cstring>

namespace ps2x::d3d12
{
    namespace
    {
        Core *g_core = nullptr;
    }

    Core *core()
    {
        return g_core;
    }
}

namespace ps2x::video
{
    namespace
    {
        using namespace ps2x::d3d12;

        class Direct3D12 final : public Backend
        {
        public:
            bool start(void *window, int width, int height, std::string &error) override
            {
                if (!device.Start(error))
                    return false;
                DXGI_SWAP_CHAIN_DESC1 desc{};
                desc.Width = static_cast<UINT>(width);
                desc.Height = static_cast<UINT>(height);
                desc.Format = device.windowFormat;
                desc.SampleDesc.Count = 1;
                desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
                desc.BufferCount = kBuffers;
                desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
                desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
                ComPtr<IDXGISwapChain1> made;
                const HRESULT result = device.factory->CreateSwapChainForHwnd(device.queue.Get(), static_cast<HWND>(window), &desc, nullptr, nullptr, &made);
                if (FAILED(result) || FAILED(made.As(&swapChain)))
                {
                    char text[64];
                    std::snprintf(text, sizeof(text), "no swap chain (0x%08lX)", static_cast<unsigned long>(result));
                    error = text;
                    return false;
                }
                device.factory->MakeWindowAssociation(static_cast<HWND>(window), DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
                if (!context.Start(&device))
                {
                    error = "no command list";
                    return false;
                }
                windowWidth = width;
                windowHeight = height;
                takeBuffers();
                ui.device = device.device.Get();
                ui.queue = device.queue.Get();
                ui.heap = device.shaderHeap.heap.Get();
                ui.format = device.windowFormat;
                ui.core = &device;
                g_core = &device;
                return true;
            }

            void resize(int width, int height) override
            {
                context.Submit();
                device.WaitForAll();
                for (Texture &buffer : buffers)
                {
                    device.targetHeap.Give(buffer.target);
                    buffer = Texture{};
                }
                if (FAILED(swapChain->ResizeBuffers(kBuffers, static_cast<UINT>(width), static_cast<UINT>(height), device.windowFormat, 0)))
                    std::fprintf(stderr, "[d3d12] the swap chain could not be made %d by %d\n", width, height);
                windowWidth = width;
                windowHeight = height;
                takeBuffers();
            }

            void setVSync(bool on) override
            {
                vsync = on;
            }

            void setFrame(const uint8_t *rgba, int width, int height) override
            {
                if (!frame || frame.width != width || frame.height != height)
                {
                    context.Destroy(frame);
                    frame = device.MakeTexture(TextureKind::Sampled, width, height);
                }
                context.Upload(frame, 0, 0, width, height, rgba);
            }

            void begin(bool visible) override
            {
                context.Begin();
                drawing = visible;
                if (!drawing)
                    return;
                Texture &back = buffers[swapChain->GetCurrentBackBufferIndex()];
                context.Target(&back, nullptr, windowWidth, windowHeight);
                const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
                context.list->ClearRenderTargetView(device.targetHeap.Cpu(back.target), black, 0, nullptr);
            }

            void drawPicture(bool card, float sourceWidth, float sourceHeight, float x, float y, float width, float height, bool smooth) override
            {
                if (!drawing)
                    return;
                Texture *source = &frame;
                if (card)
                {
                    // The renderer's thread may not change the picture
                    // until what is recorded of it here is on its way.
                    if (!showing.owns_lock())
                        showing = std::unique_lock<std::mutex>(device.showMutex);
                    source = device.shownLatest >= 0 ? &device.shown[device.shownLatest] : nullptr;
                }
                if (!source || !*source)
                    return;
                GSGpu::FillUniforms uniforms;
                uniforms.rect[0] = 2.0f * x / static_cast<float>(windowWidth) - 1.0f;
                uniforms.rect[1] = 1.0f - 2.0f * y / static_cast<float>(windowHeight);
                uniforms.rect[2] = 2.0f * (x + width) / static_cast<float>(windowWidth) - 1.0f;
                uniforms.rect[3] = 1.0f - 2.0f * (y + height) / static_cast<float>(windowHeight);
                uniforms.size[0] = sourceWidth;
                uniforms.size[1] = sourceHeight;
                uniforms.step[0] = uniforms.step[1] = 1.0f;
                uniforms.texel[0] = 1.0f / static_cast<float>(source->width);
                uniforms.texel[1] = 1.0f / static_cast<float>(source->height);
                uniforms.mode = 2;
                PipelineKey key;
                key.program = ProgramFill;
                key.target = TargetWindow;
                context.Fill(key, *source, smooth, &uniforms);
            }

            void end() override
            {
                context.Begin();
                if (drawing)
                    context.Transition(buffers[swapChain->GetCurrentBackBufferIndex()], D3D12_RESOURCE_STATE_PRESENT);
                context.Submit();
                if (showing.owns_lock())
                    showing.unlock();
                // At once, or ([display] vsync) on the screen's next refresh.
                if (drawing)
                    swapChain->Present(vsync ? 1u : 0u, 0);
                drawing = false;
            }

            bool readCardPicture(std::vector<uint8_t> &rgba, uint32_t &width, uint32_t &height) override
            {
                std::lock_guard<std::mutex> lock(device.showMutex);
                if (device.shownLatest < 0 || !device.shown[device.shownLatest])
                    return false;
                Texture &picture = device.shown[device.shownLatest];
                width = static_cast<uint32_t>(picture.width);
                height = static_cast<uint32_t>(picture.height);
                rgba.assign(static_cast<size_t>(width) * height * 4u, 0u);
                context.Read(picture, 0, 0, picture.width, picture.height, rgba.data(), picture.width);
                context.Begin();
                context.Transition(picture, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                context.Submit();
                for (size_t i = 3; i < rgba.size(); i += 4u)
                    rgba[i] = 255u;
                return true;
            }

            bool grab(std::vector<uint8_t> &rgba, int &width, int &height) override
            {
                if (!drawing)
                    return false;
                Texture &back = buffers[swapChain->GetCurrentBackBufferIndex()];
                width = windowWidth;
                height = windowHeight;
                rgba.assign(static_cast<size_t>(width) * height * 4u, 0u);
                context.Read(back, 0, 0, width, height, rgba.data(), width);
                if (showing.owns_lock())
                    showing.unlock();
                // Whatever is drawn after this goes into the same picture.
                context.Target(&back, nullptr, windowWidth, windowHeight);
                for (size_t i = 3; i < rgba.size(); i += 4u)
                    rgba[i] = 255u;
                return true;
            }

            void *uiDevice() override { return &ui; }
            void *uiCommands() override { return drawing ? context.list.Get() : nullptr; }

        private:
            static constexpr UINT kBuffers = 2;

            Core device;
            Context context;
            ComPtr<IDXGISwapChain3> swapChain;
            Texture buffers[kBuffers];
            int windowWidth = 0, windowHeight = 0;
            Texture frame;
            bool drawing = false;
            bool vsync = false;
            std::unique_lock<std::mutex> showing;
            UiDevice ui{};

            void takeBuffers()
            {
                for (UINT i = 0; i < kBuffers; ++i)
                {
                    Texture &buffer = buffers[i];
                    buffer = Texture{};
                    if (FAILED(swapChain->GetBuffer(i, IID_PPV_ARGS(&buffer.resource))))
                        continue;
                    buffer.kind = TextureKind::Colour;
                    buffer.state = D3D12_RESOURCE_STATE_PRESENT;
                    buffer.width = windowWidth;
                    buffer.height = windowHeight;
                    buffer.target = device.targetHeap.Take();
                    device.device->CreateRenderTargetView(buffer.resource.Get(), nullptr, device.targetHeap.Cpu(buffer.target));
                }
            }
        };
    }

    std::unique_ptr<Backend> makeDirect3D12()
    {
        return std::make_unique<Direct3D12>();
    }
}

#else

namespace ps2x::video
{
    std::unique_ptr<Backend> makeDirect3D12() { return nullptr; }
}

#endif
