// Dear ImGui's frame, drawn by whichever API shows the game: see
// ps2_video.h. rlImGui stays what feeds it the keys, the mouse and the
// window's size from raylib; with Direct3D 12 or Vulkan the drawing is Dear
// ImGui's own renderer for that API, into the frame's command list.

#include "video_internal.h"

#include "imgui.h"

// rlImGui.h brings raylib.h, whose names and Windows' (which Direct3D's
// headers bring) collide: these three are all of it that is used here.
extern "C"
{
    void rlImGuiBegin(void);
    void rlImGuiBeginDelta(float deltaTime);
    void rlImGuiEnd(void);
}

#if defined(_WIN32)
#include "d3d12_core.h"
#include "backends/imgui_impl_dx12.h"
#endif
#if defined(PS2X_VIDEO_VULKAN)
#include "vulkan_core.h"
#include "backends/imgui_impl_vulkan.h"
#endif

#include <algorithm>
#include <mutex>

namespace ps2x::video
{
    namespace
    {
        Api g_started = Api::OpenGL; // whose renderer has been started

#if defined(_WIN32)
        void takeSlot(ImGui_ImplDX12_InitInfo *info, D3D12_CPU_DESCRIPTOR_HANDLE *cpu, D3D12_GPU_DESCRIPTOR_HANDLE *gpu)
        {
            d3d12::Core *core = static_cast<d3d12::Core *>(info->UserData);
            const uint32_t slot = core->shaderHeap.Take();
            *cpu = core->shaderHeap.Cpu(slot);
            *gpu = core->shaderHeap.Gpu(slot);
        }

        void giveSlot(ImGui_ImplDX12_InitInfo *info, D3D12_CPU_DESCRIPTOR_HANDLE cpu, D3D12_GPU_DESCRIPTOR_HANDLE)
        {
            d3d12::Core *core = static_cast<d3d12::Core *>(info->UserData);
            core->shaderHeap.Give(static_cast<uint32_t>((cpu.ptr - core->shaderHeap.cpu.ptr) / core->shaderHeap.step));
        }
#endif

        void startRenderer()
        {
            Backend *const drawer = backend();
            if (!drawer || g_started == api())
                return;
#if defined(_WIN32)
            if (api() == Api::Direct3D12)
            {
                const d3d12::UiDevice *device = static_cast<const d3d12::UiDevice *>(drawer->uiDevice());
                ImGui_ImplDX12_InitInfo info;
                info.Device = device->device;
                info.CommandQueue = device->queue;
                info.NumFramesInFlight = 2;
                info.RTVFormat = device->format;
                info.DSVFormat = DXGI_FORMAT_UNKNOWN;
                info.UserData = device->core;
                info.SrvDescriptorHeap = device->heap;
                info.SrvDescriptorAllocFn = takeSlot;
                info.SrvDescriptorFreeFn = giveSlot;
                if (ImGui_ImplDX12_Init(&info))
                    g_started = Api::Direct3D12;
            }
#endif
#if defined(PS2X_VIDEO_VULKAN)
            if (api() == Api::Vulkan)
            {
                const vulkan::UiDevice *device = static_cast<const vulkan::UiDevice *>(drawer->uiDevice());
                vulkan::Core *core = device->core;
                ImGui_ImplVulkan_LoadFunctions(
                    VK_API_VERSION_1_3, [](const char *name, void *instance)
                    { return vkGetInstanceProcAddr(static_cast<VkInstance>(instance), name); },
                    core->instance);
                ImGui_ImplVulkan_InitInfo info{};
                info.ApiVersion = VK_API_VERSION_1_3;
                info.Instance = core->instance;
                info.PhysicalDevice = core->physical;
                info.Device = core->device;
                info.QueueFamily = core->queueFamily;
                info.Queue = core->queue;
                info.DescriptorPoolSize = 64;
                info.MinImageCount = 2;
                info.ImageCount = std::max(2u, device->images);
                info.UseDynamicRendering = true;
                info.PipelineInfoMain.PipelineRenderingCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
                info.PipelineInfoMain.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
                info.PipelineInfoMain.PipelineRenderingCreateInfo.pColorAttachmentFormats = &core->windowFormat;
                if (ImGui_ImplVulkan_Init(&info))
                    g_started = Api::Vulkan;
            }
#endif
        }
    }

    void uiBegin()
    {
        if (api() == Api::OpenGL)
        {
            rlImGuiBegin();
            return;
        }
        startRenderer();
#if defined(_WIN32)
        if (g_started == Api::Direct3D12)
            ImGui_ImplDX12_NewFrame();
#endif
#if defined(PS2X_VIDEO_VULKAN)
        if (g_started == Api::Vulkan)
            ImGui_ImplVulkan_NewFrame();
#endif
        rlImGuiBeginDelta(frameSeconds());
    }

    void uiEnd()
    {
        if (api() == Api::OpenGL)
        {
            rlImGuiEnd();
            return;
        }
        ImGui::Render();
        void *const commands = backend() ? backend()->uiCommands() : nullptr;
        if (!commands)
            return; // the window is not being drawn (minimised)
#if defined(_WIN32)
        if (g_started == Api::Direct3D12)
            ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), static_cast<ID3D12GraphicsCommandList *>(commands));
#endif
#if defined(PS2X_VIDEO_VULKAN)
        if (g_started == Api::Vulkan)
        {
            // A texture of Dear ImGui's that is new goes to the card
            // through the queue, which takes one caller at a time.
            std::lock_guard<std::mutex> lock(vulkan::core()->queueMutex);
            ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), static_cast<VkCommandBuffer>(commands));
        }
#endif
    }

    void uiShutdown()
    {
#if defined(_WIN32)
        if (g_started == Api::Direct3D12)
            ImGui_ImplDX12_Shutdown();
#endif
#if defined(PS2X_VIDEO_VULKAN)
        if (g_started == Api::Vulkan)
        {
            vulkan::core()->WaitForAll();
            ImGui_ImplVulkan_Shutdown();
        }
#endif
        g_started = Api::OpenGL;
    }
}
