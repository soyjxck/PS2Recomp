#pragma once

// Vulkan as the window (video_vulkan.cpp) and the GS renderer
// (gs/gs_gpu_vulkan.cpp) use it, in the words of gpu_common.h: one device
// and queue, pipelines made as they are first asked for, and for each
// thread that draws a Context of its own (command buffers and the pages
// its uploads go through).
//
// Vulkan 1.3: its dynamic rendering (no render pass objects) and timeline
// semaphores (one counter says how far the card has got, as a Direct3D
// fence does). The functions are loaded by volk, so the program starts
// where there is no Vulkan at all.

#if defined(PS2X_VIDEO_VULKAN)

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef VK_USE_PLATFORM_WIN32_KHR
#define VK_USE_PLATFORM_WIN32_KHR
#endif
#endif
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include "volk.h"

#include "gpu_common.h"

#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace ps2x::vulkan
{
    using ps2x::gpu::PipelineKey;
    using ps2x::gpu::TextureKind;
    using namespace ps2x::gpu; // ProgramDraw..., TargetNone...

    struct Texture
    {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE; // none for a swap chain's image
        VkImageView view = VK_NULL_HANDLE;
        VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
        TextureKind kind = TextureKind::Sampled;
        VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
        int width = 0, height = 0;
        // Where a shader finds it: as the texture, unfiltered and
        // filtered, and (made when first wanted) as the copy of the frame.
        VkDescriptorSet sets[3]{};

        explicit operator bool() const { return image != VK_NULL_HANDLE; }
    };

    struct Core
    {
        VkInstance instance = VK_NULL_HANDLE;
        VkPhysicalDevice physical = VK_NULL_HANDLE;
        VkDevice device = VK_NULL_HANDLE;
        VkSurfaceKHR surface = VK_NULL_HANDLE;
        uint32_t queueFamily = 0;
        VkQueue queue = VK_NULL_HANDLE;
        std::mutex queueMutex; // the queue takes one caller at a time
        VkSemaphore timeline = VK_NULL_HANDLE;
        uint64_t signalled = 0;
        VkPhysicalDeviceMemoryProperties memory{};
        VkDeviceSize uniformAlignment = 256;
        VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;

        VkSampler nearest = VK_NULL_HANDLE, linear = VK_NULL_HANDLE;
        VkDescriptorSetLayout uniformLayout = VK_NULL_HANDLE, textureLayout = VK_NULL_HANDLE, frameLayout = VK_NULL_HANDLE;
        VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
        VkShaderModule drawVertex = VK_NULL_HANDLE, drawFragment = VK_NULL_HANDLE, drawFrameBlendFragment = VK_NULL_HANDLE,
                       fillVertex = VK_NULL_HANDLE, fillFragment = VK_NULL_HANDLE;
        std::mutex pipelineMutex;
        std::unordered_map<uint64_t, VkPipeline> pipelines;
        VkFormat windowFormat = VK_FORMAT_B8G8R8A8_UNORM;

        // Descriptor sets are never given back to Vulkan: a texture's go
        // to the next one made.
        std::mutex descriptorMutex;
        std::vector<VkDescriptorPool> pools;
        std::vector<VkDescriptorSet> spareTexture, spareFrame;

        // What is let go once the card has finished what was executed up
        // to `after`.
        struct Parting
        {
            uint64_t after;
            Texture texture;
        };
        std::mutex partingMutex;
        std::deque<Parting> partings;

        // The pictures the GS renderer shows and the window draws: either
        // thread touches them, and submits what it recorded of them, with
        // this held.
        std::mutex showMutex;
        Texture shown[2];
        int shownLatest = -1;

        Texture nothing; // one texel, for a set the shader does not read

        // The instance, a surface for the window, and a device that can
        // present to it.
        bool Start(void *window, std::string &error);
        uint64_t Execute(VkCommandBuffer commands, VkSemaphore wait, VkSemaphore signal);
        uint64_t Completed();
        uint64_t Signalled();
        void Wait(uint64_t value);
        void WaitForAll();
        Texture MakeTexture(TextureKind kind, int width, int height);
        void Destroy(Texture &texture, uint64_t after);
        void Collect();
        VkPipeline Pipeline(const PipelineKey &key);
        uint32_t MemoryType(uint32_t allowed, VkMemoryPropertyFlags wanted) const;
        VkDescriptorSet TakeSet(bool frame);
        VkDescriptorSet FrameSet(Texture &texture);
    };

    // The one device, once the window has started it (video_vulkan.cpp).
    Core *core();

    // What Dear ImGui's Vulkan renderer is started with (ps2_video_ui.cpp).
    struct UiDevice
    {
        Core *core = nullptr;
        uint32_t images = 2;
    };

    // A thread's commands.
    struct Context
    {
        Core *core = nullptr;
        VkCommandPool pool = VK_NULL_HANDLE;
        VkCommandBuffer commands = VK_NULL_HANDLE; // the one being recorded
        bool open = false;

        struct Buffer
        {
            VkCommandBuffer commands = VK_NULL_HANDLE;
            uint64_t busyUntil = 0;
        };
        std::vector<Buffer> buffers;
        int buffer = -1;

        struct Page
        {
            VkBuffer buffer = VK_NULL_HANDLE;
            VkDeviceMemory memory = VK_NULL_HANDLE;
            uint8_t *mapped = nullptr;
            size_t size = 0, used = 0;
            uint64_t busyUntil = 0;
            bool inUse = false;                         // by the commands being recorded
            VkDescriptorSet uniforms = VK_NULL_HANDLE; // a block of uniforms somewhere in it
        };
        std::vector<Page> pages;
        int page = -1;

        VkBuffer readBuffer = VK_NULL_HANDLE;
        VkDeviceMemory readMemory = VK_NULL_HANDLE;
        uint8_t *readMapped = nullptr;
        size_t readSize = 0;

        std::vector<Texture> leaving; // destroyed while the commands that may draw with them are still being recorded

        // Where the draws go: begun (vkCmdBeginRendering) when the first
        // of them comes, ended by anything that is not a draw.
        VkImage colourImage = VK_NULL_HANDLE, depthImage = VK_NULL_HANDLE;
        Texture *colour = nullptr, *depth = nullptr;
        int targetWidth = 0, targetHeight = 0;
        bool rendering = false;
        bool clearFirst = false; // the next rendering starts black (the window's frame)
        VkRect2D scissor{};

        // The window's frame: what the next Submit waits for (the swap
        // chain's image) and signals (that it may be presented).
        VkSemaphore waitNext = VK_NULL_HANDLE, signalNext = VK_NULL_HANDLE;

        struct Span
        {
            uint8_t *cpu = nullptr;
            VkBuffer buffer = VK_NULL_HANDLE;
            VkDeviceSize offset = 0;
            VkDescriptorSet uniforms = VK_NULL_HANDLE;
        };

        bool Start(Core *device);
        void Begin();
        uint64_t Submit();
        void Transition(Texture &texture, VkImageLayout layout);
        void MakeSampled(Texture &texture);
        void Destroy(Texture &texture);
        Span Allocate(size_t bytes, size_t alignment);
        void Upload(Texture &texture, int x, int y, int width, int height, const uint8_t *pixels);
        void Read(Texture &texture, int x, int y, int width, int height, uint8_t *out, int rowPixels);
        void Target(Texture *colour, Texture *depth, int width, int height);
        void Scissor(int x, int y, int width, int height);
        void Fill(const PipelineKey &key, Texture &source, bool linear, const void *uniforms);
        void Copy(Texture &to, int toX, int toY, Texture &from, int x, int y, int width, int height);
        void Clear(Texture &texture, float red, float green, float blue, float alpha);
        void SetVertices(const void *vertices, size_t bytes, size_t stride);
        void DrawTriangles(const PipelineKey &key, Texture &texture, Texture &frame, bool linear, const void *uniforms, size_t first, size_t count);

        void EndRendering();
        void EnsureRendering();
    };
}

#endif
