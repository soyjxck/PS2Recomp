#pragma once

// Direct3D 12 as the window (video_d3d12.cpp) and the GS renderer
// (gs/gs_gpu_d3d12.cpp) use it: one device and queue, descriptor heaps with
// a slot for every texture, pipeline states made as they are first asked
// for, and for each thread that draws a Context of its own (a command list,
// its allocators and the pages its uploads go through).

#if defined(_WIN32)

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include "gpu_common.h"

#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace ps2x::d3d12
{
    using Microsoft::WRL::ComPtr;

    using ps2x::gpu::PipelineKey;
    using ps2x::gpu::TextureKind;
    using namespace ps2x::gpu; // ProgramDraw..., TargetNone...

    struct Texture
    {
        ComPtr<ID3D12Resource> resource;
        D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
        TextureKind kind = TextureKind::Sampled;
        int width = 0, height = 0;
        uint32_t srv = UINT32_MAX;    // its slot in the shader's heap
        uint32_t target = UINT32_MAX; // its slot among the render targets, or the depth targets

        explicit operator bool() const { return resource != nullptr; }
    };

    // Descriptors of one kind, given out a slot at a time.
    struct Heap
    {
        ComPtr<ID3D12DescriptorHeap> heap;
        D3D12_CPU_DESCRIPTOR_HANDLE cpu{};
        D3D12_GPU_DESCRIPTOR_HANDLE gpu{};
        UINT step = 0;
        uint32_t capacity = 0, used = 0;
        std::vector<uint32_t> spare;
        std::mutex mutex;

        bool Start(ID3D12Device *device, D3D12_DESCRIPTOR_HEAP_TYPE type, uint32_t count, bool shaderVisible);
        uint32_t Take(); // UINT32_MAX when there is none left
        void Give(uint32_t slot);
        D3D12_CPU_DESCRIPTOR_HANDLE Cpu(uint32_t slot) const { return {cpu.ptr + static_cast<SIZE_T>(slot) * step}; }
        D3D12_GPU_DESCRIPTOR_HANDLE Gpu(uint32_t slot) const { return {gpu.ptr + static_cast<UINT64>(slot) * step}; }
    };

    struct Core
    {
        ComPtr<IDXGIFactory4> factory;
        ComPtr<ID3D12Device> device;
        ComPtr<ID3D12CommandQueue> queue;
        ComPtr<ID3D12Fence> fence;
        std::mutex queueMutex; // lists are executed and the fence signalled together
        uint64_t signalled = 0;

        Heap shaderHeap, targetHeap, depthHeap;
        ComPtr<ID3D12DescriptorHeap> samplerHeap; // nearest, linear
        UINT samplerStep = 0;
        ComPtr<ID3D12RootSignature> rootSignature;
        ComPtr<ID3DBlob> drawVertex, drawFragment, drawFrameBlendFragment, fillVertex, fillFragment;
        std::mutex pipelineMutex;
        std::unordered_map<uint64_t, ComPtr<ID3D12PipelineState>> pipelines;
        DXGI_FORMAT windowFormat = DXGI_FORMAT_R8G8B8A8_UNORM;

        // What is let go once the card has finished with everything
        // submitted before.
        struct Parting
        {
            uint64_t after;
            ComPtr<ID3D12Resource> resource;
            uint32_t srv, target;
            bool depth;
        };
        std::mutex partingMutex;
        std::deque<Parting> partings;

        // The pictures the GS renderer shows and the window draws: either
        // thread touches them, and submits what it recorded of them, with
        // this held.
        std::mutex showMutex;
        Texture shown[2];
        int shownLatest = -1;
        uint32_t shownWidth = 0, shownHeight = 0;

        Texture nothing; // one texel, for a slot the shader does not read

        bool Start(std::string &error);
        uint64_t Execute(ID3D12GraphicsCommandList *list);
        uint64_t Completed() { return fence->GetCompletedValue(); }
        void Wait(uint64_t value);
        void WaitForAll();
        Texture MakeTexture(TextureKind kind, int width, int height);
        // Let go once the card has finished what was executed up to
        // `after` (Context::Destroy knows which that is).
        void Destroy(Texture &texture, uint64_t after);
        uint64_t Signalled();
        void Collect();
        ID3D12PipelineState *Pipeline(const PipelineKey &key);
        D3D12_GPU_DESCRIPTOR_HANDLE Sampler(bool linear) const;
    };

    // The one device, once the window has started it (video_d3d12.cpp).
    Core *core();

    // What Dear ImGui's Direct3D 12 renderer is started with
    // (ps2_video_ui.cpp); it takes its textures' slots from the core's heap.
    struct UiDevice
    {
        ID3D12Device *device = nullptr;
        ID3D12CommandQueue *queue = nullptr;
        ID3D12DescriptorHeap *heap = nullptr;
        DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
        Core *core = nullptr;
    };

    // A thread's command list.
    struct Context
    {
        Core *core = nullptr;
        ComPtr<ID3D12GraphicsCommandList> list;
        bool open = false;

        struct Allocator
        {
            ComPtr<ID3D12CommandAllocator> allocator;
            uint64_t busyUntil = 0;
        };
        std::vector<Allocator> allocators;
        int allocator = -1;

        struct Page
        {
            ComPtr<ID3D12Resource> buffer;
            uint8_t *mapped = nullptr;
            size_t size = 0, used = 0;
            uint64_t busyUntil = 0;
            bool inUse = false; // by the list being recorded
        };
        std::vector<Page> pages;
        int page = -1;

        ComPtr<ID3D12Resource> readBuffer;
        size_t readSize = 0;

        std::vector<Texture> leaving; // destroyed while the list that may draw with them is still being recorded

        struct Span
        {
            uint8_t *cpu = nullptr;
            D3D12_GPU_VIRTUAL_ADDRESS gpu = 0;
            ID3D12Resource *buffer = nullptr;
            UINT64 offset = 0;
        };

        bool Start(Core *device);
        void Begin();        // the list open, with the heaps and the root signature set
        uint64_t Submit();   // what was recorded on its way; 0 if nothing was
        void Transition(Texture &texture, D3D12_RESOURCE_STATES state);
        // As a shader reads it: how a picture is left for another thread.
        void MakeSampled(Texture &texture) { Transition(texture, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE); }
        // A texture of this thread's, no longer wanted: it lasts until the
        // card has finished the list being recorded.
        void Destroy(Texture &texture);
        Span Allocate(size_t bytes, size_t alignment);
        // Pixels of four bytes each into a rectangle of a texture.
        void Upload(Texture &texture, int x, int y, int width, int height, const uint8_t *pixels);
        // A rectangle of a texture's pixels, four bytes each, into rows
        // `rowPixels` long. Submits and waits.
        void Read(Texture &texture, int x, int y, int width, int height, uint8_t *out, int rowPixels);
        // Where what follows is drawn: either may be null. The viewport is
        // `width` by `height` from the first corner, and so is the scissor
        // until it is set.
        void Target(Texture *colour, Texture *depth, int width, int height);
        void Scissor(int x, int y, int width, int height);
        // The fill shader over a rectangle of the target: `uniforms` is a
        // GSGpu::FillUniforms.
        void Fill(const PipelineKey &key, Texture &source, bool linear, const void *uniforms);
        // A rectangle of one texture's pixels into another of the same
        // format (colour: depth is copied whole or not at all, and is drawn
        // across instead).
        void Copy(Texture &to, int toX, int toY, Texture &from, int x, int y, int width, int height);
        // All of a Colour or Float texture one colour, or of a Depth one zero.
        void Clear(Texture &texture, float red, float green, float blue, float alpha);
        // Vertices for DrawTriangles, copied where the card reads them.
        void SetVertices(const void *vertices, size_t bytes, size_t stride);
        // The draw shader: `uniforms` is a GSGpu::DrawUniforms; `texture`
        // and `frame` are what it reads at t1 and t2.
        void DrawTriangles(const PipelineKey &key, Texture &texture, Texture &frame, bool linear, const void *uniforms, size_t first, size_t count);
    };
}

#endif
