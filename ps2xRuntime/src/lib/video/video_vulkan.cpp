// The window drawn with Vulkan: see ps2_video.h and vulkan_core.h.

#include "video_internal.h"

#if defined(PS2X_VIDEO_VULKAN)

#include "vulkan_core.h"
#include "../gs/gs_gpu_internal.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace ps2x::vulkan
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
        using namespace ps2x::vulkan;

        class Vulkan final : public Backend
        {
        public:
            bool start(void *window, int width, int height, std::string &error) override
            {
                if (!device.Start(window, error))
                    return false;
                if (!context.Start(&device))
                {
                    error = "no command pool";
                    return false;
                }
                for (int i = 0; i < kSlots; ++i)
                {
                    VkSemaphoreCreateInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
                    if (vkCreateSemaphore(device.device, &info, nullptr, &acquired[i]) != VK_SUCCESS ||
                        vkCreateSemaphore(device.device, &info, nullptr, &rendered[i]) != VK_SUCCESS)
                    {
                        error = "no semaphores";
                        return false;
                    }
                }
                if (!makeSwapChain(width, height))
                {
                    error = "no swap chain";
                    return false;
                }
                ui.core = &device;
                g_core = &device;
                return true;
            }

            void resize(int width, int height) override
            {
                context.Submit();
                device.WaitForAll();
                makeSwapChain(width, height);
            }

            void setVSync(bool on) override
            {
                if (on == vsync)
                    return;
                vsync = on;
                stale = true; // the swap chain is made again, in the other mode, before the next frame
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
                drawing = false;
                if (!visible || swapChain == VK_NULL_HANDLE)
                    return;
                if (stale)
                    resize(wantedWidth, wantedHeight);
                slot = (slot + 1) % kSlots;
                VkResult result = vkAcquireNextImageKHR(device.device, swapChain, UINT64_MAX, acquired[slot], VK_NULL_HANDLE, &image);
                if (result == VK_ERROR_OUT_OF_DATE_KHR)
                {
                    resize(wantedWidth, wantedHeight);
                    if (swapChain == VK_NULL_HANDLE)
                        return;
                    result = vkAcquireNextImageKHR(device.device, swapChain, UINT64_MAX, acquired[slot], VK_NULL_HANDLE, &image);
                }
                if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR)
                    return;
                stale = result == VK_SUBOPTIMAL_KHR;
                drawing = true;
                context.Begin();
                context.waitNext = acquired[slot];
                images[image].layout = VK_IMAGE_LAYOUT_UNDEFINED; // what it held is not wanted
                context.Target(&images[image], nullptr, static_cast<int>(extent.width), static_cast<int>(extent.height));
                context.clearFirst = true;
                context.EnsureRendering();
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
                const float wide = static_cast<float>(extent.width), high = static_cast<float>(extent.height);
                GSGpu::FillUniforms uniforms;
                uniforms.rect[0] = 2.0f * x / wide - 1.0f;
                uniforms.rect[1] = 2.0f * y / high - 1.0f;
                uniforms.rect[2] = 2.0f * (x + width) / wide - 1.0f;
                uniforms.rect[3] = 2.0f * (y + height) / high - 1.0f;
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
                {
                    context.Transition(images[image], VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
                    context.signalNext = rendered[slot];
                }
                context.Submit();
                if (showing.owns_lock())
                    showing.unlock();
                if (!drawing)
                    return;
                drawing = false;
                VkPresentInfoKHR info{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
                info.waitSemaphoreCount = 1;
                info.pWaitSemaphores = &rendered[slot];
                info.swapchainCount = 1;
                info.pSwapchains = &swapChain;
                info.pImageIndices = &image;
                VkResult result;
                {
                    std::lock_guard<std::mutex> lock(device.queueMutex);
                    result = vkQueuePresentKHR(device.queue, &info);
                }
                if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR)
                    stale = true;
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
                context.MakeSampled(picture);
                context.Submit();
                for (size_t i = 3; i < rgba.size(); i += 4u)
                    rgba[i] = 255u;
                return true;
            }

            bool grab(std::vector<uint8_t> &rgba, int &width, int &height) override
            {
                if (!drawing || !readable)
                    return false;
                width = static_cast<int>(extent.width);
                height = static_cast<int>(extent.height);
                rgba.assign(static_cast<size_t>(width) * height * 4u, 0u);
                context.Read(images[image], 0, 0, width, height, rgba.data(), width);
                if (showing.owns_lock())
                    showing.unlock();
                // Whatever is drawn after this goes into the same picture.
                context.Target(&images[image], nullptr, width, height);
                const bool blueFirst = device.windowFormat == VK_FORMAT_B8G8R8A8_UNORM;
                for (size_t i = 0; i < rgba.size(); i += 4u)
                {
                    if (blueFirst)
                        std::swap(rgba[i], rgba[i + 2u]);
                    rgba[i + 3u] = 255u;
                }
                return true;
            }

            void *uiDevice() override { return &ui; }
            void *uiCommands() override
            {
                if (!drawing)
                    return nullptr;
                context.EnsureRendering();
                return context.commands;
            }

        private:
            static constexpr int kSlots = 4;

            Core device;
            Context context;
            VkSwapchainKHR swapChain = VK_NULL_HANDLE;
            std::vector<Texture> images;
            VkExtent2D extent{};
            int wantedWidth = 0, wantedHeight = 0;
            VkSemaphore acquired[kSlots]{}, rendered[kSlots]{};
            int slot = 0;
            uint32_t image = 0;
            bool drawing = false, stale = false, readable = false;
            bool vsync = false;
            Texture frame;
            std::unique_lock<std::mutex> showing;
            UiDevice ui{};

            // A swap chain for the window as it is now; none while it has
            // no size. The card is idle when this is called.
            bool makeSwapChain(int width, int height)
            {
                wantedWidth = width;
                wantedHeight = height;
                stale = false;
                for (Texture &old : images)
                    vkDestroyImageView(device.device, old.view, nullptr);
                images.clear();
                const VkSwapchainKHR before = swapChain;
                swapChain = VK_NULL_HANDLE;

                VkSurfaceCapabilitiesKHR caps{};
                if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(device.physical, device.surface, &caps) != VK_SUCCESS)
                    return false;
                extent = caps.currentExtent;
                if (extent.width == UINT32_MAX)
                {
                    extent.width = std::clamp(static_cast<uint32_t>(std::max(width, 1)), caps.minImageExtent.width, caps.maxImageExtent.width);
                    extent.height = std::clamp(static_cast<uint32_t>(std::max(height, 1)), caps.minImageExtent.height, caps.maxImageExtent.height);
                }
                if (extent.width == 0u || extent.height == 0u)
                {
                    if (before != VK_NULL_HANDLE)
                        vkDestroySwapchainKHR(device.device, before, nullptr);
                    return true; // minimised: made again when it has a size
                }

                uint32_t count = 0;
                vkGetPhysicalDeviceSurfaceFormatsKHR(device.physical, device.surface, &count, nullptr);
                std::vector<VkSurfaceFormatKHR> formats(count);
                vkGetPhysicalDeviceSurfaceFormatsKHR(device.physical, device.surface, &count, formats.data());
                if (formats.empty())
                    return false;
                VkSurfaceFormatKHR format = formats[0];
                for (const VkSurfaceFormatKHR &offered : formats)
                    if (offered.format == VK_FORMAT_B8G8R8A8_UNORM || offered.format == VK_FORMAT_R8G8B8A8_UNORM)
                    {
                        format = offered;
                        break;
                    }
                device.windowFormat = format.format;

                // The frame is timed by the window loop, as with OpenGL:
                // the newest picture at once, where the card can. With
                // [display] vsync each picture waits its turn at the
                // screen's refresh instead: first in, first out, which
                // every card has.
                vkGetPhysicalDeviceSurfacePresentModesKHR(device.physical, device.surface, &count, nullptr);
                std::vector<VkPresentModeKHR> modes(count);
                vkGetPhysicalDeviceSurfacePresentModesKHR(device.physical, device.surface, &count, modes.data());
                VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
                if (!vsync)
                    for (const VkPresentModeKHR wanted : {VK_PRESENT_MODE_IMMEDIATE_KHR, VK_PRESENT_MODE_MAILBOX_KHR})
                        if (std::find(modes.begin(), modes.end(), wanted) != modes.end())
                            mode = wanted;

                VkSwapchainCreateInfoKHR info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
                info.surface = device.surface;
                info.minImageCount = std::max(caps.minImageCount, 3u);
                if (caps.maxImageCount != 0u)
                    info.minImageCount = std::min(info.minImageCount, caps.maxImageCount);
                info.imageFormat = format.format;
                info.imageColorSpace = format.colorSpace;
                info.imageExtent = extent;
                info.imageArrayLayers = 1;
                readable = (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0u;
                info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | (readable ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0u);
                info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
                info.preTransform = caps.currentTransform;
                info.compositeAlpha = (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR
                                                                                                        : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
                info.presentMode = mode;
                info.clipped = VK_TRUE;
                info.oldSwapchain = before;
                const VkResult result = vkCreateSwapchainKHR(device.device, &info, nullptr, &swapChain);
                if (before != VK_NULL_HANDLE)
                    vkDestroySwapchainKHR(device.device, before, nullptr);
                if (result != VK_SUCCESS)
                {
                    std::fprintf(stderr, "[vulkan] no swap chain %u by %u (%d)\n", extent.width, extent.height, static_cast<int>(result));
                    swapChain = VK_NULL_HANDLE;
                    return false;
                }
                vkGetSwapchainImagesKHR(device.device, swapChain, &count, nullptr);
                std::vector<VkImage> made(count);
                vkGetSwapchainImagesKHR(device.device, swapChain, &count, made.data());
                images.resize(count);
                for (uint32_t i = 0; i < count; ++i)
                {
                    Texture &texture = images[i];
                    texture.image = made[i];
                    texture.kind = TextureKind::Colour;
                    texture.format = format.format;
                    texture.width = static_cast<int>(extent.width);
                    texture.height = static_cast<int>(extent.height);
                    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
                    view.image = made[i];
                    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
                    view.format = format.format;
                    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                    vkCreateImageView(device.device, &view, nullptr, &texture.view);
                }
                ui.images = count;
                return true;
            }
        };
    }

    std::unique_ptr<Backend> makeVulkan()
    {
        return std::make_unique<Vulkan>();
    }
}

#endif
