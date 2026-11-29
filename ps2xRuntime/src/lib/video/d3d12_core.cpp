// Direct3D 12's device and a thread's command list: see d3d12_core.h.

#include "d3d12_core.h"

#if defined(_WIN32)

#include <d3dcompiler.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "../gs/gs_gpu_shaders_hlsl.inl"

namespace ps2x::d3d12
{
    namespace
    {
        constexpr size_t kPageSize = 4u * 1024u * 1024u;
        ComPtr<ID3D12InfoQueue> g_messages; // with PS2X_GRAPHICS_DEBUG

        bool failed(HRESULT result, const char *what, std::string *error = nullptr)
        {
            if (SUCCEEDED(result))
                return false;
            char text[160];
            std::snprintf(text, sizeof(text), "%s (0x%08lX)", what, static_cast<unsigned long>(result));
            if (error)
                *error = text;
            else
                std::fprintf(stderr, "[d3d12] %s\n", text);
            return true;
        }

        ComPtr<ID3DBlob> compile(const char *source, const char *target, const char *name, std::string &error)
        {
            ComPtr<ID3DBlob> code, messages;
            // IEEE strictness: the shaders round as the GS does, which no
            // rearranging of their arithmetic may change.
            const HRESULT result = D3DCompile(source, std::strlen(source), name, nullptr, nullptr, "main", target,
                                              D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS, 0, &code, &messages);
            if (FAILED(result))
            {
                error = std::string(name) + ": " +
                        (messages ? std::string(static_cast<const char *>(messages->GetBufferPointer()), messages->GetBufferSize()) : "not compiled");
                return nullptr;
            }
            return code;
        }

        void printMessages()
        {
            if (!g_messages)
                return;
            const UINT64 count = g_messages->GetNumStoredMessages();
            for (UINT64 i = 0; i < count; ++i)
            {
                SIZE_T size = 0;
                g_messages->GetMessage(i, nullptr, &size);
                std::vector<uint8_t> bytes(size);
                D3D12_MESSAGE *message = reinterpret_cast<D3D12_MESSAGE *>(bytes.data());
                if (SUCCEEDED(g_messages->GetMessage(i, message, &size)))
                    std::fprintf(stderr, "[d3d12] %s\n", message->pDescription);
            }
            g_messages->ClearStoredMessages();
        }

        DXGI_FORMAT formatOf(TextureKind kind)
        {
            return kind == TextureKind::Float || kind == TextureKind::FloatSampled ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM;
        }
    }

    bool Heap::Start(ID3D12Device *device, D3D12_DESCRIPTOR_HEAP_TYPE type, uint32_t count, bool shaderVisible)
    {
        D3D12_DESCRIPTOR_HEAP_DESC desc{};
        desc.Type = type;
        desc.NumDescriptors = count;
        desc.Flags = shaderVisible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        if (failed(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&heap)), "descriptor heap"))
            return false;
        cpu = heap->GetCPUDescriptorHandleForHeapStart();
        if (shaderVisible)
            gpu = heap->GetGPUDescriptorHandleForHeapStart();
        step = device->GetDescriptorHandleIncrementSize(type);
        capacity = count;
        return true;
    }

    uint32_t Heap::Take()
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (!spare.empty())
        {
            const uint32_t slot = spare.back();
            spare.pop_back();
            return slot;
        }
        return used < capacity ? used++ : UINT32_MAX;
    }

    void Heap::Give(uint32_t slot)
    {
        if (slot == UINT32_MAX)
            return;
        std::lock_guard<std::mutex> lock(mutex);
        spare.push_back(slot);
    }

    bool Core::Start(std::string &error)
    {
        // The program is linked to load these only when they are called
        // (CMakeLists.txt): asked for here, so that their absence is a
        // sentence and not a fault.
        for (const wchar_t *library : {L"dxgi.dll", L"d3d12.dll", L"d3dcompiler_47.dll"})
            if (!LoadLibraryW(library))
            {
                error = "this Windows has no Direct3D 12";
                return false;
            }
        const bool debug = std::getenv("PS2X_GRAPHICS_DEBUG") != nullptr;
        if (debug)
        {
            ComPtr<ID3D12Debug> layer;
            if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&layer))))
                layer->EnableDebugLayer();
        }
        if (failed(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)), "no DXGI factory", &error))
            return false;

        // The fastest card there is, unless PS2X_D3D12_WARP asks for
        // Windows' own software one.
        ComPtr<IDXGIAdapter1> adapter;
        const bool warp = std::getenv("PS2X_D3D12_WARP") != nullptr;
        ComPtr<IDXGIFactory6> factory6;
        factory.As(&factory6);
        for (UINT i = 0;; ++i)
        {
            ComPtr<IDXGIAdapter1> candidate;
            const HRESULT found = factory6 ? factory6->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&candidate))
                                           : factory->EnumAdapters1(i, &candidate);
            if (found == DXGI_ERROR_NOT_FOUND || FAILED(found))
                break;
            DXGI_ADAPTER_DESC1 desc{};
            candidate->GetDesc1(&desc);
            if (((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) != warp)
                continue;
            if (SUCCEEDED(D3D12CreateDevice(candidate.Get(), D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), nullptr)))
            {
                adapter = candidate;
                char name[128] = "";
                WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name, sizeof(name), nullptr, nullptr);
                std::fprintf(stderr, "[d3d12] %s\n", name);
                break;
            }
        }
        if (!adapter)
        {
            error = "no graphics card with Direct3D 12";
            return false;
        }
        if (failed(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)), "no Direct3D 12 device", &error))
            return false;
        if (debug)
            device.As(&g_messages);

        D3D12_COMMAND_QUEUE_DESC queueDesc{};
        queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (failed(device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&queue)), "no command queue", &error) ||
            failed(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "no fence", &error))
            return false;

        if (!shaderHeap.Start(device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 65536, true) ||
            !targetHeap.Start(device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 8192, false) ||
            !depthHeap.Start(device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 2048, false))
        {
            error = "no descriptor heaps";
            return false;
        }
        {
            D3D12_DESCRIPTOR_HEAP_DESC desc{};
            desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
            desc.NumDescriptors = 2;
            desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
            if (failed(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&samplerHeap)), "no sampler heap", &error))
                return false;
            samplerStep = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
            D3D12_CPU_DESCRIPTOR_HANDLE at = samplerHeap->GetCPUDescriptorHandleForHeapStart();
            for (int i = 0; i < 2; ++i)
            {
                D3D12_SAMPLER_DESC sampler{};
                sampler.Filter = i == 0 ? D3D12_FILTER_MIN_MAG_MIP_POINT : D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
                sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
                sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
                sampler.MaxLOD = D3D12_FLOAT32_MAX;
                device->CreateSampler(&sampler, at);
                at.ptr += samplerStep;
            }
        }

        // b0 the uniforms; t1 the texture and s1 its sampler; t2 the copy
        // of the frame, only ever read a texel at a time.
        {
            D3D12_DESCRIPTOR_RANGE ranges[3]{};
            ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            ranges[0].NumDescriptors = 1;
            ranges[0].BaseShaderRegister = 1;
            ranges[1] = ranges[0];
            ranges[1].BaseShaderRegister = 2;
            ranges[2].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
            ranges[2].NumDescriptors = 1;
            ranges[2].BaseShaderRegister = 1;
            D3D12_ROOT_PARAMETER parameters[4]{};
            parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
            parameters[0].Descriptor.ShaderRegister = 0;
            parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            for (int i = 0; i < 3; ++i)
            {
                parameters[1 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
                parameters[1 + i].DescriptorTable.NumDescriptorRanges = 1;
                parameters[1 + i].DescriptorTable.pDescriptorRanges = &ranges[i];
                parameters[1 + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            }
            D3D12_STATIC_SAMPLER_DESC frameSampler{};
            frameSampler.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
            frameSampler.AddressU = frameSampler.AddressV = frameSampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            frameSampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
            frameSampler.MaxLOD = D3D12_FLOAT32_MAX;
            frameSampler.ShaderRegister = 2;
            frameSampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            D3D12_ROOT_SIGNATURE_DESC desc{};
            desc.NumParameters = 4;
            desc.pParameters = parameters;
            desc.NumStaticSamplers = 1;
            desc.pStaticSamplers = &frameSampler;
            desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
            ComPtr<ID3DBlob> blob, messages;
            if (failed(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &messages), "root signature", &error) ||
                failed(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&rootSignature)),
                       "root signature", &error))
                return false;
        }

        drawVertex = compile(kDrawVertexHlsl, "vs_5_0", "draw vertex shader", error);
        drawFragment = compile(kDrawFragmentHlsl, "ps_5_0", "draw pixel shader", error);
        drawFrameBlendFragment = compile(kDrawFrameBlendFragmentHlsl, "ps_5_0", "draw pixel shader, blended by the frame's alpha", error);
        fillVertex = compile(kFillVertexHlsl, "vs_5_0", "fill vertex shader", error);
        fillFragment = compile(kFillFragmentHlsl, "ps_5_0", "fill pixel shader", error);
        if (!drawVertex || !drawFragment || !drawFrameBlendFragment || !fillVertex || !fillFragment)
            return false;

        // Never written, never read for what it holds.
        {
            D3D12_HEAP_PROPERTIES heap{};
            heap.Type = D3D12_HEAP_TYPE_DEFAULT;
            D3D12_RESOURCE_DESC desc{};
            desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            desc.Width = desc.Height = 1;
            desc.DepthOrArraySize = desc.MipLevels = 1;
            desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            desc.SampleDesc.Count = 1;
            if (failed(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr,
                                                       IID_PPV_ARGS(&nothing.resource)),
                       "a texture", &error))
                return false;
            nothing.state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            nothing.width = nothing.height = 1;
            nothing.srv = shaderHeap.Take();
            device->CreateShaderResourceView(nothing.resource.Get(), nullptr, shaderHeap.Cpu(nothing.srv));
        }
        return true;
    }

    uint64_t Core::Execute(ID3D12GraphicsCommandList *list)
    {
        std::lock_guard<std::mutex> lock(queueMutex);
        ID3D12CommandList *lists[] = {list};
        queue->ExecuteCommandLists(1, lists);
        queue->Signal(fence.Get(), ++signalled);
        return signalled;
    }

    void Core::Wait(uint64_t value)
    {
        if (fence->GetCompletedValue() >= value)
            return;
        thread_local HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (SUCCEEDED(fence->SetEventOnCompletion(value, event)))
            WaitForSingleObject(event, INFINITE);
    }

    void Core::WaitForAll()
    {
        uint64_t value;
        {
            std::lock_guard<std::mutex> lock(queueMutex);
            value = ++signalled;
            queue->Signal(fence.Get(), value);
        }
        Wait(value);
    }

    Texture Core::MakeTexture(TextureKind kind, int width, int height)
    {
        Texture made;
        made.kind = kind;
        made.width = std::max(width, 1);
        made.height = std::max(height, 1);
        const bool colourTarget = kind == TextureKind::Colour || kind == TextureKind::Float, depth = kind == TextureKind::Depth;
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = static_cast<UINT64>(made.width);
        desc.Height = static_cast<UINT>(made.height);
        desc.DepthOrArraySize = desc.MipLevels = 1;
        desc.Format = depth ? DXGI_FORMAT_R32_TYPELESS : formatOf(kind);
        desc.SampleDesc.Count = 1;
        desc.Flags = colourTarget ? D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET
                                  : depth ? D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL : D3D12_RESOURCE_FLAG_NONE;
        D3D12_CLEAR_VALUE clear{};
        clear.Format = depth ? DXGI_FORMAT_D32_FLOAT : desc.Format;
        made.state = colourTarget ? D3D12_RESOURCE_STATE_RENDER_TARGET : depth ? D3D12_RESOURCE_STATE_DEPTH_WRITE : D3D12_RESOURCE_STATE_COPY_DEST;
        if (failed(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, made.state, colourTarget || depth ? &clear : nullptr,
                                                   IID_PPV_ARGS(&made.resource)),
                   "a texture"))
            return Texture{};
        made.srv = shaderHeap.Take();
        if (made.srv == UINT32_MAX)
        {
            std::fprintf(stderr, "[d3d12] no room for another texture\n");
            return Texture{};
        }
        if (depth)
        {
            D3D12_SHADER_RESOURCE_VIEW_DESC view{};
            view.Format = DXGI_FORMAT_R32_FLOAT;
            view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            view.Texture2D.MipLevels = 1;
            device->CreateShaderResourceView(made.resource.Get(), &view, shaderHeap.Cpu(made.srv));
            made.target = depthHeap.Take();
            D3D12_DEPTH_STENCIL_VIEW_DESC target{};
            target.Format = DXGI_FORMAT_D32_FLOAT;
            target.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
            device->CreateDepthStencilView(made.resource.Get(), &target, depthHeap.Cpu(made.target));
        }
        else
        {
            device->CreateShaderResourceView(made.resource.Get(), nullptr, shaderHeap.Cpu(made.srv));
            if (colourTarget)
            {
                made.target = targetHeap.Take();
                device->CreateRenderTargetView(made.resource.Get(), nullptr, targetHeap.Cpu(made.target));
            }
        }
        return made;
    }

    void Core::Collect()
    {
        printMessages();
        const uint64_t completed = Completed();
        std::lock_guard<std::mutex> lock(partingMutex);
        while (!partings.empty() && partings.front().after <= completed)
        {
            Parting &gone = partings.front();
            shaderHeap.Give(gone.srv);
            (gone.depth ? depthHeap : targetHeap).Give(gone.target);
            partings.pop_front();
        }
    }

    D3D12_GPU_DESCRIPTOR_HANDLE Core::Sampler(bool linear) const
    {
        D3D12_GPU_DESCRIPTOR_HANDLE at = samplerHeap->GetGPUDescriptorHandleForHeapStart();
        at.ptr += linear ? samplerStep : 0u;
        return at;
    }

    ID3D12PipelineState *Core::Pipeline(const PipelineKey &key)
    {
        std::lock_guard<std::mutex> lock(pipelineMutex);
        const uint64_t packed = key.Packed();
        const auto found = pipelines.find(packed);
        if (found != pipelines.end())
            return found->second.Get();

        static const D3D12_INPUT_ELEMENT_DESC kVertex[] = {
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 1, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 2, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 3, DXGI_FORMAT_R32_FLOAT, 0, 28, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        };
        static const D3D12_BLEND kFactor[] = {D3D12_BLEND_ZERO, D3D12_BLEND_ONE, D3D12_BLEND_SRC1_COLOR, D3D12_BLEND_DEST_COLOR,
                                              D3D12_BLEND_DEST_ALPHA};
        // As OpenGL's and Vulkan's: source less destination, and the reverse.
        static const D3D12_BLEND_OP kOp[] = {D3D12_BLEND_OP_ADD, D3D12_BLEND_OP_SUBTRACT, D3D12_BLEND_OP_REV_SUBTRACT};
        static const D3D12_COMPARISON_FUNC kDepth[] = {D3D12_COMPARISON_FUNC_ALWAYS, D3D12_COMPARISON_FUNC_ALWAYS,
                                                       D3D12_COMPARISON_FUNC_GREATER_EQUAL, D3D12_COMPARISON_FUNC_GREATER};
        const bool fill = key.program == ProgramFill;
        ID3DBlob *vertex = fill ? fillVertex.Get() : drawVertex.Get();
        ID3DBlob *fragment = fill ? fillFragment.Get() : key.program == ProgramDrawFrameBlend ? drawFrameBlendFragment.Get() : drawFragment.Get();

        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = rootSignature.Get();
        desc.VS = {vertex->GetBufferPointer(), vertex->GetBufferSize()};
        desc.PS = {fragment->GetBufferPointer(), fragment->GetBufferSize()};
        D3D12_RENDER_TARGET_BLEND_DESC &blend = desc.BlendState.RenderTarget[0];
        blend.BlendEnable = key.blendEnable ? TRUE : FALSE;
        blend.SrcBlend = kFactor[key.sourceColour];
        blend.DestBlend = kFactor[key.destColour];
        blend.BlendOp = kOp[key.blendOp];
        blend.SrcBlendAlpha = kFactor[key.sourceAlpha];
        blend.DestBlendAlpha = kFactor[key.destAlpha];
        blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        blend.RenderTargetWriteMask = key.writeMask;
        desc.SampleMask = UINT_MAX;
        desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        desc.RasterizerState.DepthClipEnable = TRUE;
        desc.DepthStencilState.DepthEnable = key.depth != 0u ? TRUE : FALSE;
        desc.DepthStencilState.DepthWriteMask = key.depthWrite ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
        desc.DepthStencilState.DepthFunc = kDepth[key.depth & 3u];
        if (!fill)
            desc.InputLayout = {kVertex, 4};
        desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        desc.NumRenderTargets = key.target == TargetNone ? 0u : 1u;
        desc.RTVFormats[0] = key.target == TargetNone    ? DXGI_FORMAT_UNKNOWN
                             : key.target == TargetFloat ? DXGI_FORMAT_R32_FLOAT
                             : key.target == TargetWindow ? windowFormat : DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.DSVFormat = key.depth != 0u ? DXGI_FORMAT_D32_FLOAT : DXGI_FORMAT_UNKNOWN;
        desc.SampleDesc.Count = 1;
        ComPtr<ID3D12PipelineState> made;
        if (failed(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&made)), "a pipeline state"))
            printMessages();
        ID3D12PipelineState *state = made.Get();
        pipelines.emplace(packed, std::move(made));
        return state;
    }

    bool Context::Start(Core *device)
    {
        core = device;
        allocators.emplace_back();
        if (failed(core->device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocators[0].allocator)), "command allocator") ||
            failed(core->device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocators[0].allocator.Get(), nullptr, IID_PPV_ARGS(&list)),
                   "command list"))
            return false;
        list->Close();
        return true;
    }

    void Context::Begin()
    {
        if (open)
            return;
        const uint64_t completed = core->Completed();
        allocator = -1;
        for (size_t i = 0; i < allocators.size(); ++i)
            if (allocators[i].busyUntil <= completed)
            {
                allocator = static_cast<int>(i);
                break;
            }
        if (allocator < 0)
        {
            allocators.emplace_back();
            allocator = static_cast<int>(allocators.size()) - 1;
            core->device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocators[allocator].allocator));
        }
        allocators[allocator].allocator->Reset();
        list->Reset(allocators[allocator].allocator.Get(), nullptr);
        ID3D12DescriptorHeap *heaps[] = {core->shaderHeap.heap.Get(), core->samplerHeap.Get()};
        list->SetDescriptorHeaps(2, heaps);
        list->SetGraphicsRootSignature(core->rootSignature.Get());
        open = true;
    }

    void Context::Destroy(Texture &texture)
    {
        if (!texture.resource)
            return;
        leaving.push_back(std::move(texture));
        texture = Texture{};
        if (!open)
            Submit();
    }

    uint64_t Context::Submit()
    {
        if (!open)
        {
            // Nothing recorded here draws with them: what has been
            // executed is all that may.
            const uint64_t executed = core->Signalled();
            for (Texture &gone : leaving)
                core->Destroy(gone, executed);
            leaving.clear();
            return 0;
        }
        list->Close();
        const uint64_t value = core->Execute(list.Get());
        for (Texture &gone : leaving)
            core->Destroy(gone, value);
        leaving.clear();
        allocators[allocator].busyUntil = value;
        for (Page &used : pages)
            if (used.inUse)
            {
                used.inUse = false;
                used.busyUntil = value;
            }
        page = -1;
        open = false;
        core->Collect();
        return value;
    }

    void Context::Transition(Texture &texture, D3D12_RESOURCE_STATES state)
    {
        if (texture.state == state || !texture.resource)
            return;
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = texture.resource.Get();
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = texture.state;
        barrier.Transition.StateAfter = state;
        list->ResourceBarrier(1, &barrier);
        texture.state = state;
    }

    Context::Span Context::Allocate(size_t bytes, size_t alignment)
    {
        if (page >= 0)
        {
            Page &current = pages[page];
            const size_t at = (current.used + alignment - 1u) / alignment * alignment;
            if (at + bytes <= current.size)
            {
                current.used = at + bytes;
                return {current.mapped + at, current.buffer->GetGPUVirtualAddress() + at, current.buffer.Get(), at};
            }
        }
        const uint64_t completed = core->Completed();
        page = -1;
        for (size_t i = 0; i < pages.size(); ++i)
            if (!pages[i].inUse && pages[i].busyUntil <= completed && pages[i].size >= bytes)
            {
                page = static_cast<int>(i);
                break;
            }
        if (page < 0)
        {
            Page made;
            made.size = std::max(bytes, kPageSize);
            D3D12_HEAP_PROPERTIES heap{};
            heap.Type = D3D12_HEAP_TYPE_UPLOAD;
            D3D12_RESOURCE_DESC desc{};
            desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            desc.Width = made.size;
            desc.Height = 1;
            desc.DepthOrArraySize = desc.MipLevels = 1;
            desc.SampleDesc.Count = 1;
            desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            void *mapped = nullptr;
            if (failed(core->device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                             IID_PPV_ARGS(&made.buffer)),
                       "an upload page") ||
                failed(made.buffer->Map(0, nullptr, &mapped), "an upload page"))
                std::abort(); // the card has no memory left for four megabytes
            made.mapped = static_cast<uint8_t *>(mapped);
            pages.push_back(std::move(made));
            page = static_cast<int>(pages.size()) - 1;
        }
        Page &taken = pages[page];
        taken.inUse = true;
        taken.used = bytes;
        return {taken.mapped, taken.buffer->GetGPUVirtualAddress(), taken.buffer.Get(), 0};
    }

    void Context::Upload(Texture &texture, int x, int y, int width, int height, const uint8_t *pixels)
    {
        if (!texture.resource || width <= 0 || height <= 0)
            return;
        Begin();
        const UINT pitch = (static_cast<UINT>(width) * 4u + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u);
        const Span span = Allocate(static_cast<size_t>(pitch) * height, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
        for (int row = 0; row < height; ++row)
            std::memcpy(span.cpu + static_cast<size_t>(row) * pitch, pixels + static_cast<size_t>(row) * width * 4u, static_cast<size_t>(width) * 4u);
        Transition(texture, D3D12_RESOURCE_STATE_COPY_DEST);
        D3D12_TEXTURE_COPY_LOCATION to{}, from{};
        to.pResource = texture.resource.Get();
        to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        from.pResource = span.buffer;
        from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        from.PlacedFootprint.Offset = span.offset;
        from.PlacedFootprint.Footprint.Format = formatOf(texture.kind);
        from.PlacedFootprint.Footprint.Width = static_cast<UINT>(width);
        from.PlacedFootprint.Footprint.Height = static_cast<UINT>(height);
        from.PlacedFootprint.Footprint.Depth = 1;
        from.PlacedFootprint.Footprint.RowPitch = pitch;
        list->CopyTextureRegion(&to, static_cast<UINT>(x), static_cast<UINT>(y), 0, &from, nullptr);
    }

    void Context::Read(Texture &texture, int x, int y, int width, int height, uint8_t *out, int rowPixels)
    {
        if (!texture.resource || width <= 0 || height <= 0)
            return;
        const UINT pitch = (static_cast<UINT>(width) * 4u + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u);
        const size_t bytes = static_cast<size_t>(pitch) * height;
        if (readSize < bytes)
        {
            readBuffer.Reset();
            readSize = std::max(bytes, static_cast<size_t>(1024u * 1024u));
            D3D12_HEAP_PROPERTIES heap{};
            heap.Type = D3D12_HEAP_TYPE_READBACK;
            D3D12_RESOURCE_DESC desc{};
            desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            desc.Width = readSize;
            desc.Height = 1;
            desc.DepthOrArraySize = desc.MipLevels = 1;
            desc.SampleDesc.Count = 1;
            desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            if (failed(core->device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                             IID_PPV_ARGS(&readBuffer)),
                       "a read-back buffer"))
            {
                readSize = 0;
                return;
            }
        }
        Begin();
        Transition(texture, D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION to{}, from{};
        to.pResource = readBuffer.Get();
        to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        to.PlacedFootprint.Footprint.Format = formatOf(texture.kind);
        to.PlacedFootprint.Footprint.Width = static_cast<UINT>(width);
        to.PlacedFootprint.Footprint.Height = static_cast<UINT>(height);
        to.PlacedFootprint.Footprint.Depth = 1;
        to.PlacedFootprint.Footprint.RowPitch = pitch;
        from.pResource = texture.resource.Get();
        from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        const D3D12_BOX box{static_cast<UINT>(x), static_cast<UINT>(y), 0u, static_cast<UINT>(x + width), static_cast<UINT>(y + height), 1u};
        list->CopyTextureRegion(&to, 0, 0, 0, &from, &box);
        core->Wait(Submit());
        void *mapped = nullptr;
        const D3D12_RANGE range{0, bytes};
        if (failed(readBuffer->Map(0, &range, &mapped), "a read-back"))
            return;
        for (int row = 0; row < height; ++row)
            std::memcpy(out + static_cast<size_t>(row) * rowPixels * 4u, static_cast<const uint8_t *>(mapped) + static_cast<size_t>(row) * pitch,
                        static_cast<size_t>(width) * 4u);
        const D3D12_RANGE none{0, 0};
        readBuffer->Unmap(0, &none);
    }

    void Context::Target(Texture *colour, Texture *depth, int width, int height)
    {
        Begin();
        if (colour)
            Transition(*colour, D3D12_RESOURCE_STATE_RENDER_TARGET);
        if (depth)
            Transition(*depth, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        const D3D12_CPU_DESCRIPTOR_HANDLE colourAt = colour ? core->targetHeap.Cpu(colour->target) : D3D12_CPU_DESCRIPTOR_HANDLE{};
        const D3D12_CPU_DESCRIPTOR_HANDLE depthAt = depth ? core->depthHeap.Cpu(depth->target) : D3D12_CPU_DESCRIPTOR_HANDLE{};
        list->OMSetRenderTargets(colour ? 1u : 0u, colour ? &colourAt : nullptr, FALSE, depth ? &depthAt : nullptr);
        const D3D12_VIEWPORT viewport{0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
        list->RSSetViewports(1, &viewport);
        Scissor(0, 0, width, height);
    }

    void Context::Scissor(int x, int y, int width, int height)
    {
        const D3D12_RECT rect{x, y, x + width, y + height};
        list->RSSetScissorRects(1, &rect);
    }

    void Context::Fill(const PipelineKey &key, Texture &source, bool linear, const void *uniforms)
    {
        ID3D12PipelineState *state = core->Pipeline(key);
        if (!state || !source.resource)
            return;
        Transition(source, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        const Span span = Allocate(256, D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
        std::memcpy(span.cpu, uniforms, 64);
        list->SetPipelineState(state);
        list->SetGraphicsRootConstantBufferView(0, span.gpu);
        list->SetGraphicsRootDescriptorTable(1, core->shaderHeap.Gpu(source.srv));
        list->SetGraphicsRootDescriptorTable(2, core->shaderHeap.Gpu(core->nothing.srv));
        list->SetGraphicsRootDescriptorTable(3, core->Sampler(linear));
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        list->DrawInstanced(4, 1, 0, 0);
    }

    void Context::Copy(Texture &to, int toX, int toY, Texture &from, int x, int y, int width, int height)
    {
        if (!to.resource || !from.resource || width <= 0 || height <= 0)
            return;
        Begin();
        Transition(from, D3D12_RESOURCE_STATE_COPY_SOURCE);
        Transition(to, D3D12_RESOURCE_STATE_COPY_DEST);
        D3D12_TEXTURE_COPY_LOCATION target{}, source{};
        target.pResource = to.resource.Get();
        source.pResource = from.resource.Get();
        const D3D12_BOX box{static_cast<UINT>(x), static_cast<UINT>(y), 0u, static_cast<UINT>(x + width), static_cast<UINT>(y + height), 1u};
        list->CopyTextureRegion(&target, static_cast<UINT>(toX), static_cast<UINT>(toY), 0, &source, &box);
    }

    void Context::Clear(Texture &texture, float red, float green, float blue, float alpha)
    {
        if (!texture.resource)
            return;
        Begin();
        if (texture.kind == TextureKind::Depth)
        {
            Transition(texture, D3D12_RESOURCE_STATE_DEPTH_WRITE);
            list->ClearDepthStencilView(core->depthHeap.Cpu(texture.target), D3D12_CLEAR_FLAG_DEPTH, 0.0f, 0, 0, nullptr);
        }
        else
        {
            Transition(texture, D3D12_RESOURCE_STATE_RENDER_TARGET);
            const float colour[4] = {red, green, blue, alpha};
            list->ClearRenderTargetView(core->targetHeap.Cpu(texture.target), colour, 0, nullptr);
        }
    }

    void Context::SetVertices(const void *vertices, size_t bytes, size_t stride)
    {
        Begin();
        const Span span = Allocate(std::max<size_t>(bytes, 4u), 4u);
        std::memcpy(span.cpu, vertices, bytes);
        D3D12_VERTEX_BUFFER_VIEW view{};
        view.BufferLocation = span.gpu;
        view.SizeInBytes = static_cast<UINT>(bytes);
        view.StrideInBytes = static_cast<UINT>(stride);
        list->IASetVertexBuffers(0, 1, &view);
    }

    void Context::DrawTriangles(const PipelineKey &key, Texture &texture, Texture &frame, bool linear, const void *uniforms, size_t first, size_t count)
    {
        ID3D12PipelineState *state = core->Pipeline(key);
        if (!state)
            return;
        Transition(texture, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        Transition(frame, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        const Span span = Allocate(256, D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
        std::memcpy(span.cpu, uniforms, 192);
        list->SetPipelineState(state);
        list->SetGraphicsRootConstantBufferView(0, span.gpu);
        list->SetGraphicsRootDescriptorTable(1, core->shaderHeap.Gpu(texture.srv));
        list->SetGraphicsRootDescriptorTable(2, core->shaderHeap.Gpu(frame.srv));
        list->SetGraphicsRootDescriptorTable(3, core->Sampler(linear));
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        list->DrawInstanced(static_cast<UINT>(count), 1, static_cast<UINT>(first), 0);
    }

    uint64_t Core::Signalled()
    {
        std::lock_guard<std::mutex> lock(queueMutex);
        return signalled;
    }

    void Core::Destroy(Texture &texture, uint64_t after)
    {
        if (!texture.resource)
            return;
        Parting gone;
        gone.after = after;
        gone.resource = std::move(texture.resource);
        gone.srv = texture.srv;
        gone.target = texture.target;
        gone.depth = texture.kind == TextureKind::Depth;
        texture = Texture{};
        std::lock_guard<std::mutex> lock(partingMutex);
        partings.push_back(std::move(gone));
    }
}

#endif
