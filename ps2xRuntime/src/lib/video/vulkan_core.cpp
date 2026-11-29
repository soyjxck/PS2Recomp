// Vulkan's device and a thread's commands: see vulkan_core.h.

#include "vulkan_core.h"

#if defined(PS2X_VIDEO_VULKAN)

#if defined(_WIN32)
#include <windows.h> // volk declares only the handles Vulkan's own headers need
#endif

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "../gs/gs_gpu_shaders_spirv.inl"

namespace ps2x::vulkan
{
    namespace
    {
        constexpr size_t kPageSize = 4u * 1024u * 1024u;
        constexpr VkDeviceSize kUniformRange = 256;

        bool failed(VkResult result, const char *what, std::string *error = nullptr)
        {
            if (result == VK_SUCCESS)
                return false;
            char text[160];
            std::snprintf(text, sizeof(text), "%s (%d)", what, static_cast<int>(result));
            if (error)
                *error = text;
            else
                std::fprintf(stderr, "[vulkan] %s\n", text);
            return true;
        }

        VKAPI_ATTR VkBool32 VKAPI_CALL said(VkDebugUtilsMessageSeverityFlagBitsEXT, VkDebugUtilsMessageTypeFlagsEXT,
                                            const VkDebugUtilsMessengerCallbackDataEXT *data, void *)
        {
            std::fprintf(stderr, "[vulkan] %s\n", data->pMessage);
            return VK_FALSE;
        }

        VkFormat formatOf(TextureKind kind)
        {
            return kind == TextureKind::Depth                                          ? VK_FORMAT_D32_SFLOAT
                   : kind == TextureKind::Float || kind == TextureKind::FloatSampled ? VK_FORMAT_R32_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM;
        }

        VkImageAspectFlags aspectOf(const Texture &texture)
        {
            return texture.kind == TextureKind::Depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
        }

        VkImageLayout sampledLayout(const Texture &texture)
        {
            return texture.kind == TextureKind::Depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        }

        // What touches an image in a layout, for the barrier that takes it
        // from or to it.
        void uses(VkImageLayout layout, VkAccessFlags &access, VkPipelineStageFlags &stage)
        {
            switch (layout)
            {
            case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
                access = VK_ACCESS_TRANSFER_WRITE_BIT;
                stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
                break;
            case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
                access = VK_ACCESS_TRANSFER_READ_BIT;
                stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
                break;
            case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
            case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL:
                access = VK_ACCESS_SHADER_READ_BIT;
                stage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
                break;
            case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
                access = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
                stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
                break;
            case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
                access = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
                stage = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
                break;
            default: // undefined (nothing to wait for) and present (nothing after it here)
                access = 0;
                stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
                break;
            }
        }

        VkShaderModule shader(VkDevice device, const uint32_t *words, size_t bytes)
        {
            VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            info.codeSize = bytes;
            info.pCode = words;
            VkShaderModule made = VK_NULL_HANDLE;
            failed(vkCreateShaderModule(device, &info, nullptr, &made), "a shader");
            return made;
        }
    }

    bool Core::Start(void *window, std::string &error)
    {
        if (volkInitialize() != VK_SUCCESS)
        {
            error = "no Vulkan on this computer";
            return false;
        }
        const bool debug = std::getenv("PS2X_GRAPHICS_DEBUG") != nullptr;
        bool layer = false;
        if (debug)
        {
            uint32_t count = 0;
            vkEnumerateInstanceLayerProperties(&count, nullptr);
            std::vector<VkLayerProperties> layers(count);
            vkEnumerateInstanceLayerProperties(&count, layers.data());
            for (const VkLayerProperties &known : layers)
                layer = layer || std::strcmp(known.layerName, "VK_LAYER_KHRONOS_validation") == 0;
        }
        {
            VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
            app.pApplicationName = "ps2x";
            app.apiVersion = VK_API_VERSION_1_3;
            std::vector<const char *> extensions = {VK_KHR_SURFACE_EXTENSION_NAME};
#if defined(_WIN32)
            extensions.push_back(VK_KHR_WIN32_SURFACE_EXTENSION_NAME);
#endif
            if (layer)
                extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
            const char *const validation = "VK_LAYER_KHRONOS_validation";
            VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
            info.pApplicationInfo = &app;
            info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
            info.ppEnabledExtensionNames = extensions.data();
            info.enabledLayerCount = layer ? 1u : 0u;
            info.ppEnabledLayerNames = &validation;
            if (failed(vkCreateInstance(&info, nullptr, &instance), "no Vulkan 1.3 instance", &error))
                return false;
        }
        volkLoadInstance(instance);
        if (layer)
        {
            VkDebugUtilsMessengerCreateInfoEXT info{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
            info.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
            info.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                               VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
            info.pfnUserCallback = said;
            vkCreateDebugUtilsMessengerEXT(instance, &info, nullptr, &messenger);
        }
#if defined(_WIN32)
        {
            VkWin32SurfaceCreateInfoKHR info{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
            info.hinstance = GetModuleHandleW(nullptr);
            info.hwnd = static_cast<HWND>(window);
            if (failed(vkCreateWin32SurfaceKHR(instance, &info, nullptr, &surface), "no surface for the window", &error))
                return false;
        }
#else
        (void)window;
        error = "no window surface on this system yet";
        return false;
#endif

        // A card with Vulkan 1.3, the second blend source the GS's blends
        // are made with, and a queue that draws and presents: a separate
        // card before one built into the processor.
        {
            uint32_t count = 0;
            vkEnumeratePhysicalDevices(instance, &count, nullptr);
            std::vector<VkPhysicalDevice> cards(count);
            vkEnumeratePhysicalDevices(instance, &count, cards.data());
            int best = -1;
            for (VkPhysicalDevice card : cards)
            {
                VkPhysicalDeviceProperties properties{};
                vkGetPhysicalDeviceProperties(card, &properties);
                VkPhysicalDeviceFeatures features{};
                vkGetPhysicalDeviceFeatures(card, &features);
                if (properties.apiVersion < VK_API_VERSION_1_3 || !features.dualSrcBlend)
                    continue;
                uint32_t families = 0;
                vkGetPhysicalDeviceQueueFamilyProperties(card, &families, nullptr);
                std::vector<VkQueueFamilyProperties> family(families);
                vkGetPhysicalDeviceQueueFamilyProperties(card, &families, family.data());
                for (uint32_t i = 0; i < families; ++i)
                {
                    VkBool32 presents = VK_FALSE;
                    vkGetPhysicalDeviceSurfaceSupportKHR(card, i, surface, &presents);
                    if (!(family[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) || !presents)
                        continue;
                    const int score = properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU     ? 3
                                      : properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 : 1;
                    if (score > best)
                    {
                        best = score;
                        physical = card;
                        queueFamily = i;
                        uniformAlignment = std::max<VkDeviceSize>(properties.limits.minUniformBufferOffsetAlignment, 16);
                    }
                    break;
                }
            }
            if (physical == VK_NULL_HANDLE)
            {
                error = "no graphics card with Vulkan 1.3 and dual source blending";
                return false;
            }
            VkPhysicalDeviceProperties properties{};
            vkGetPhysicalDeviceProperties(physical, &properties);
            std::fprintf(stderr, "[vulkan] %s\n", properties.deviceName);
            vkGetPhysicalDeviceMemoryProperties(physical, &memory);
        }
        {
            const float priority = 1.0f;
            VkDeviceQueueCreateInfo queueInfo{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
            queueInfo.queueFamilyIndex = queueFamily;
            queueInfo.queueCount = 1;
            queueInfo.pQueuePriorities = &priority;
            VkPhysicalDeviceVulkan13Features features13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
            features13.dynamicRendering = VK_TRUE;
            VkPhysicalDeviceVulkan12Features features12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
            features12.timelineSemaphore = VK_TRUE;
            features12.pNext = &features13;
            VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
            features.features.dualSrcBlend = VK_TRUE;
            features.pNext = &features12;
            const char *const extensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
            VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
            info.pNext = &features;
            info.queueCreateInfoCount = 1;
            info.pQueueCreateInfos = &queueInfo;
            info.enabledExtensionCount = 1;
            info.ppEnabledExtensionNames = extensions;
            if (failed(vkCreateDevice(physical, &info, nullptr, &device), "no Vulkan device", &error))
                return false;
        }
        volkLoadDevice(device);
        vkGetDeviceQueue(device, queueFamily, 0, &queue);
        {
            VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
            type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
            VkSemaphoreCreateInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            info.pNext = &type;
            if (failed(vkCreateSemaphore(device, &info, nullptr, &timeline), "no timeline semaphore", &error))
                return false;
        }
        for (int i = 0; i < 2; ++i)
        {
            VkSamplerCreateInfo info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
            info.magFilter = info.minFilter = i == 0 ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
            info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
            info.addressModeU = info.addressModeV = info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            info.maxLod = VK_LOD_CLAMP_NONE;
            if (failed(vkCreateSampler(device, &info, nullptr, i == 0 ? &nearest : &linear), "no sampler", &error))
                return false;
        }

        // Set 0 the uniforms (a place in a page), set 1 the texture, set 2
        // the copy of the frame: the bindings are the shaders' (1 and 2).
        {
            const auto layout = [this](uint32_t binding, VkDescriptorType type, VkShaderStageFlags stages, VkDescriptorSetLayout &made)
            {
                VkDescriptorSetLayoutBinding at{};
                at.binding = binding;
                at.descriptorType = type;
                at.descriptorCount = 1;
                at.stageFlags = stages;
                VkDescriptorSetLayoutCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
                info.bindingCount = 1;
                info.pBindings = &at;
                return vkCreateDescriptorSetLayout(device, &info, nullptr, &made);
            };
            if (failed(layout(0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, uniformLayout),
                       "no descriptor layout", &error) ||
                failed(layout(1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_SHADER_STAGE_FRAGMENT_BIT, textureLayout), "no descriptor layout", &error) ||
                failed(layout(2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_SHADER_STAGE_FRAGMENT_BIT, frameLayout), "no descriptor layout", &error))
                return false;
            const VkDescriptorSetLayout sets[] = {uniformLayout, textureLayout, frameLayout};
            VkPipelineLayoutCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
            info.setLayoutCount = 3;
            info.pSetLayouts = sets;
            if (failed(vkCreatePipelineLayout(device, &info, nullptr, &pipelineLayout), "no pipeline layout", &error))
                return false;
        }
        drawVertex = shader(device, kDrawVertexSpirv, sizeof(kDrawVertexSpirv));
        drawFragment = shader(device, kDrawFragmentSpirv, sizeof(kDrawFragmentSpirv));
        drawFrameBlendFragment = shader(device, kDrawFrameBlendFragmentSpirv, sizeof(kDrawFrameBlendFragmentSpirv));
        fillVertex = shader(device, kFillVertexSpirv, sizeof(kFillVertexSpirv));
        fillFragment = shader(device, kFillFragmentSpirv, sizeof(kFillFragmentSpirv));
        if (!drawVertex || !drawFragment || !drawFrameBlendFragment || !fillVertex || !fillFragment)
        {
            error = "the shaders were refused";
            return false;
        }
        nothing = MakeTexture(TextureKind::Sampled, 1, 1);
        if (!nothing)
        {
            error = "no texture";
            return false;
        }
        return true;
    }

    uint64_t Core::Execute(VkCommandBuffer commands, VkSemaphore wait, VkSemaphore signal)
    {
        std::lock_guard<std::mutex> lock(queueMutex);
        const uint64_t value = ++signalled;
        const VkSemaphore signals[2] = {timeline, signal};
        const uint64_t signalValues[2] = {value, 0};
        const uint64_t waitValue = 0;
        const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkTimelineSemaphoreSubmitInfo values{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
        values.waitSemaphoreValueCount = wait ? 1u : 0u;
        values.pWaitSemaphoreValues = &waitValue;
        values.signalSemaphoreValueCount = signal ? 2u : 1u;
        values.pSignalSemaphoreValues = signalValues;
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        info.pNext = &values;
        info.waitSemaphoreCount = wait ? 1u : 0u;
        info.pWaitSemaphores = &wait;
        info.pWaitDstStageMask = &waitStage;
        info.commandBufferCount = commands ? 1u : 0u;
        info.pCommandBuffers = &commands;
        info.signalSemaphoreCount = signal ? 2u : 1u;
        info.pSignalSemaphores = signals;
        failed(vkQueueSubmit(queue, 1, &info, VK_NULL_HANDLE), "commands were refused");
        return value;
    }

    uint64_t Core::Completed()
    {
        uint64_t value = 0;
        vkGetSemaphoreCounterValue(device, timeline, &value);
        return value;
    }

    uint64_t Core::Signalled()
    {
        std::lock_guard<std::mutex> lock(queueMutex);
        return signalled;
    }

    void Core::Wait(uint64_t value)
    {
        VkSemaphoreWaitInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
        info.semaphoreCount = 1;
        info.pSemaphores = &timeline;
        info.pValues = &value;
        vkWaitSemaphores(device, &info, UINT64_MAX);
    }

    void Core::WaitForAll()
    {
        Wait(Execute(VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE));
    }

    uint32_t Core::MemoryType(uint32_t allowed, VkMemoryPropertyFlags wanted) const
    {
        for (uint32_t i = 0; i < memory.memoryTypeCount; ++i)
            if ((allowed & (1u << i)) && (memory.memoryTypes[i].propertyFlags & wanted) == wanted)
                return i;
        return UINT32_MAX;
    }

    VkDescriptorSet Core::TakeSet(bool frame)
    {
        std::lock_guard<std::mutex> lock(descriptorMutex);
        std::vector<VkDescriptorSet> &spare = frame ? spareFrame : spareTexture;
        if (!spare.empty())
        {
            const VkDescriptorSet set = spare.back();
            spare.pop_back();
            return set;
        }
        const VkDescriptorSetLayout layout = frame ? frameLayout : textureLayout;
        for (int attempt = 0; attempt < 2; ++attempt)
        {
            if (!pools.empty())
            {
                VkDescriptorSetAllocateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
                info.descriptorPool = pools.back();
                info.descriptorSetCount = 1;
                info.pSetLayouts = &layout;
                VkDescriptorSet set = VK_NULL_HANDLE;
                if (vkAllocateDescriptorSets(device, &info, &set) == VK_SUCCESS)
                    return set;
            }
            const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2048}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 64}};
            VkDescriptorPoolCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            info.maxSets = 2112;
            info.poolSizeCount = 2;
            info.pPoolSizes = sizes;
            VkDescriptorPool pool = VK_NULL_HANDLE;
            if (failed(vkCreateDescriptorPool(device, &info, nullptr, &pool), "no descriptor pool"))
                return VK_NULL_HANDLE;
            pools.push_back(pool);
        }
        return VK_NULL_HANDLE;
    }

    VkDescriptorSet Core::FrameSet(Texture &texture)
    {
        if (texture.sets[2] == VK_NULL_HANDLE && texture.image != VK_NULL_HANDLE)
        {
            texture.sets[2] = TakeSet(true);
            VkDescriptorImageInfo image{nearest, texture.view, sampledLayout(texture)};
            VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            write.dstSet = texture.sets[2];
            write.dstBinding = 2;
            write.descriptorCount = 1;
            write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            write.pImageInfo = &image;
            vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
        }
        return texture.sets[2];
    }

    Texture Core::MakeTexture(TextureKind kind, int width, int height)
    {
        Texture made;
        made.kind = kind;
        made.format = formatOf(kind);
        made.width = std::max(width, 1);
        made.height = std::max(height, 1);
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = made.format;
        info.extent = {static_cast<uint32_t>(made.width), static_cast<uint32_t>(made.height), 1u};
        info.mipLevels = info.arrayLayers = 1;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.tiling = VK_IMAGE_TILING_OPTIMAL;
        info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        if (kind == TextureKind::Colour || kind == TextureKind::Float)
            info.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        else if (kind == TextureKind::Depth)
            info.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (failed(vkCreateImage(device, &info, nullptr, &made.image), "a texture"))
            return Texture{};
        VkMemoryRequirements needs{};
        vkGetImageMemoryRequirements(device, made.image, &needs);
        VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocation.allocationSize = needs.size;
        allocation.memoryTypeIndex = MemoryType(needs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (allocation.memoryTypeIndex == UINT32_MAX)
            allocation.memoryTypeIndex = MemoryType(needs.memoryTypeBits, 0);
        if (failed(vkAllocateMemory(device, &allocation, nullptr, &made.memory), "a texture's memory") ||
            failed(vkBindImageMemory(device, made.image, made.memory, 0), "a texture's memory"))
        {
            vkDestroyImage(device, made.image, nullptr);
            if (made.memory)
                vkFreeMemory(device, made.memory, nullptr);
            return Texture{};
        }
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = made.image;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = made.format;
        view.subresourceRange = {aspectOf(made), 0, 1, 0, 1};
        if (failed(vkCreateImageView(device, &view, nullptr, &made.view), "a texture's view"))
        {
            vkDestroyImage(device, made.image, nullptr);
            vkFreeMemory(device, made.memory, nullptr);
            return Texture{};
        }
        for (int i = 0; i < 2; ++i)
        {
            made.sets[i] = TakeSet(false);
            VkDescriptorImageInfo image{i == 0 ? nearest : linear, made.view, sampledLayout(made)};
            VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            write.dstSet = made.sets[i];
            write.dstBinding = 1;
            write.descriptorCount = 1;
            write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            write.pImageInfo = &image;
            vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
        }
        return made;
    }

    void Core::Destroy(Texture &texture, uint64_t after)
    {
        if (texture.image == VK_NULL_HANDLE)
            return;
        Parting gone{after, texture};
        texture = Texture{};
        std::lock_guard<std::mutex> lock(partingMutex);
        partings.push_back(gone);
    }

    void Core::Collect()
    {
        const uint64_t completed = Completed();
        std::lock_guard<std::mutex> lock(partingMutex);
        while (!partings.empty() && partings.front().after <= completed)
        {
            Texture &gone = partings.front().texture;
            vkDestroyImageView(device, gone.view, nullptr);
            if (gone.memory != VK_NULL_HANDLE)
            {
                vkDestroyImage(device, gone.image, nullptr);
                vkFreeMemory(device, gone.memory, nullptr);
            }
            {
                std::lock_guard<std::mutex> sets(descriptorMutex);
                for (int i = 0; i < 2; ++i)
                    if (gone.sets[i] != VK_NULL_HANDLE)
                        spareTexture.push_back(gone.sets[i]);
                if (gone.sets[2] != VK_NULL_HANDLE)
                    spareFrame.push_back(gone.sets[2]);
            }
            partings.pop_front();
        }
    }

    VkPipeline Core::Pipeline(const PipelineKey &key)
    {
        std::lock_guard<std::mutex> lock(pipelineMutex);
        const uint64_t packed = key.Packed();
        const auto found = pipelines.find(packed);
        if (found != pipelines.end())
            return found->second;

        static const VkBlendFactor kFactor[] = {VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_SRC1_COLOR, VK_BLEND_FACTOR_DST_COLOR,
                                                VK_BLEND_FACTOR_DST_ALPHA};
        static const VkBlendOp kOp[] = {VK_BLEND_OP_ADD, VK_BLEND_OP_SUBTRACT, VK_BLEND_OP_REVERSE_SUBTRACT};
        static const VkCompareOp kDepth[] = {VK_COMPARE_OP_ALWAYS, VK_COMPARE_OP_ALWAYS, VK_COMPARE_OP_GREATER_OR_EQUAL, VK_COMPARE_OP_GREATER};
        const bool fill = key.program == ProgramFill;

        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0].sType = stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = fill ? fillVertex : drawVertex;
        stages[0].pName = "main";
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = fill ? fillFragment : key.program == ProgramDrawFrameBlend ? drawFrameBlendFragment : drawFragment;
        stages[1].pName = "main";

        const VkVertexInputBindingDescription binding{0, 32, VK_VERTEX_INPUT_RATE_VERTEX};
        const VkVertexInputAttributeDescription attributes[] = {
            {0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0},
            {1, 0, VK_FORMAT_R32G32B32_SFLOAT, 12},
            {2, 0, VK_FORMAT_R8G8B8A8_UNORM, 24},
            {3, 0, VK_FORMAT_R32_SFLOAT, 28},
        };
        VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        if (!fill)
        {
            vertexInput.vertexBindingDescriptionCount = 1;
            vertexInput.pVertexBindingDescriptions = &binding;
            vertexInput.vertexAttributeDescriptionCount = 4;
            vertexInput.pVertexAttributeDescriptions = attributes;
        }
        VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        assembly.topology = fill ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        viewport.viewportCount = viewport.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        raster.polygonMode = VK_POLYGON_MODE_FILL;
        raster.cullMode = VK_CULL_MODE_NONE;
        raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        raster.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        depth.depthTestEnable = key.depth != 0u ? VK_TRUE : VK_FALSE;
        depth.depthWriteEnable = key.depthWrite ? VK_TRUE : VK_FALSE;
        depth.depthCompareOp = kDepth[key.depth & 3u];
        VkPipelineColorBlendAttachmentState attachment{};
        attachment.blendEnable = key.blendEnable ? VK_TRUE : VK_FALSE;
        attachment.srcColorBlendFactor = kFactor[key.sourceColour];
        attachment.dstColorBlendFactor = kFactor[key.destColour];
        attachment.colorBlendOp = kOp[key.blendOp];
        attachment.srcAlphaBlendFactor = kFactor[key.sourceAlpha];
        attachment.dstAlphaBlendFactor = kFactor[key.destAlpha];
        attachment.alphaBlendOp = VK_BLEND_OP_ADD;
        attachment.colorWriteMask = key.writeMask;
        VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blend.attachmentCount = key.target == TargetNone ? 0u : 1u;
        blend.pAttachments = &attachment;
        const VkDynamicState dynamics[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dynamic.dynamicStateCount = 2;
        dynamic.pDynamicStates = dynamics;
        const VkFormat colourFormat = key.target == TargetFloat ? VK_FORMAT_R32_SFLOAT : key.target == TargetWindow ? windowFormat : VK_FORMAT_R8G8B8A8_UNORM;
        VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        rendering.colorAttachmentCount = key.target == TargetNone ? 0u : 1u;
        rendering.pColorAttachmentFormats = &colourFormat;
        rendering.depthAttachmentFormat = key.depth != 0u ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_UNDEFINED;

        VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        info.pNext = &rendering;
        info.stageCount = 2;
        info.pStages = stages;
        info.pVertexInputState = &vertexInput;
        info.pInputAssemblyState = &assembly;
        info.pViewportState = &viewport;
        info.pRasterizationState = &raster;
        info.pMultisampleState = &samples;
        info.pDepthStencilState = &depth;
        info.pColorBlendState = &blend;
        info.pDynamicState = &dynamic;
        info.layout = pipelineLayout;
        VkPipeline made = VK_NULL_HANDLE;
        failed(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &made), "a pipeline");
        pipelines.emplace(packed, made);
        return made;
    }

    bool Context::Start(Core *device)
    {
        core = device;
        VkCommandPoolCreateInfo info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        info.queueFamilyIndex = core->queueFamily;
        return !failed(vkCreateCommandPool(core->device, &info, nullptr, &pool), "command pool");
    }

    void Context::Begin()
    {
        if (open)
            return;
        const uint64_t completed = core->Completed();
        buffer = -1;
        for (size_t i = 0; i < buffers.size(); ++i)
            if (buffers[i].busyUntil <= completed)
            {
                buffer = static_cast<int>(i);
                break;
            }
        if (buffer < 0)
        {
            VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            info.commandPool = pool;
            info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            info.commandBufferCount = 1;
            Buffer made;
            vkAllocateCommandBuffers(core->device, &info, &made.commands);
            buffers.push_back(made);
            buffer = static_cast<int>(buffers.size()) - 1;
        }
        commands = buffers[buffer].commands;
        VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(commands, &info);
        rendering = false;
        colourImage = depthImage = VK_NULL_HANDLE;
        colour = depth = nullptr;
        open = true;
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
        EndRendering();
        vkEndCommandBuffer(commands);
        const uint64_t value = core->Execute(commands, waitNext, signalNext);
        waitNext = signalNext = VK_NULL_HANDLE;
        for (Texture &gone : leaving)
            core->Destroy(gone, value);
        leaving.clear();
        buffers[buffer].busyUntil = value;
        for (Page &used : pages)
            if (used.inUse)
            {
                used.inUse = false;
                used.busyUntil = value;
            }
        page = -1;
        open = false;
        colourImage = depthImage = VK_NULL_HANDLE;
        colour = depth = nullptr;
        core->Collect();
        return value;
    }

    void Context::EndRendering()
    {
        if (!rendering)
            return;
        vkCmdEndRendering(commands);
        rendering = false;
    }

    void Context::Transition(Texture &texture, VkImageLayout layout)
    {
        if (texture.layout == layout || texture.image == VK_NULL_HANDLE)
            return;
        EndRendering();
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        VkPipelineStageFlags from = 0, to = 0;
        uses(texture.layout, barrier.srcAccessMask, from);
        uses(layout, barrier.dstAccessMask, to);
        barrier.oldLayout = texture.layout;
        barrier.newLayout = layout;
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = texture.image;
        barrier.subresourceRange = {aspectOf(texture), 0, 1, 0, 1};
        vkCmdPipelineBarrier(commands, from, to, 0, 0, nullptr, 0, nullptr, 1, &barrier);
        texture.layout = layout;
    }

    void Context::MakeSampled(Texture &texture)
    {
        Transition(texture, sampledLayout(texture));
    }

    void Context::Destroy(Texture &texture)
    {
        if (texture.image == VK_NULL_HANDLE)
            return;
        if (texture.image == colourImage || texture.image == depthImage)
        {
            EndRendering();
            colourImage = depthImage = VK_NULL_HANDLE;
            colour = depth = nullptr;
        }
        leaving.push_back(texture);
        texture = Texture{};
        if (!open)
            Submit();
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
                return {current.mapped + at, current.buffer, at, current.uniforms};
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
            VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            info.size = made.size;
            info.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
            void *mapped = nullptr;
            VkMemoryRequirements needs{};
            if (failed(vkCreateBuffer(core->device, &info, nullptr, &made.buffer), "an upload page"))
                std::abort();
            vkGetBufferMemoryRequirements(core->device, made.buffer, &needs);
            VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            allocation.allocationSize = needs.size;
            allocation.memoryTypeIndex = core->MemoryType(needs.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            if (failed(vkAllocateMemory(core->device, &allocation, nullptr, &made.memory), "an upload page") ||
                failed(vkBindBufferMemory(core->device, made.buffer, made.memory, 0), "an upload page") ||
                failed(vkMapMemory(core->device, made.memory, 0, VK_WHOLE_SIZE, 0, &mapped), "an upload page"))
                std::abort(); // the card has no memory left for four megabytes
            made.mapped = static_cast<uint8_t *>(mapped);
            // Uniforms anywhere in it: the set says how many bytes, each
            // draw says from where.
            {
                std::lock_guard<std::mutex> lock(core->descriptorMutex);
                for (int attempt = 0; attempt < 2 && made.uniforms == VK_NULL_HANDLE; ++attempt)
                {
                    if (!core->pools.empty())
                    {
                        VkDescriptorSetAllocateInfo set{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
                        set.descriptorPool = core->pools.back();
                        set.descriptorSetCount = 1;
                        set.pSetLayouts = &core->uniformLayout;
                        if (vkAllocateDescriptorSets(core->device, &set, &made.uniforms) == VK_SUCCESS)
                            break;
                        made.uniforms = VK_NULL_HANDLE;
                    }
                    const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2048}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 64}};
                    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
                    poolInfo.maxSets = 2112;
                    poolInfo.poolSizeCount = 2;
                    poolInfo.pPoolSizes = sizes;
                    VkDescriptorPool made_pool = VK_NULL_HANDLE;
                    if (vkCreateDescriptorPool(core->device, &poolInfo, nullptr, &made_pool) != VK_SUCCESS)
                        break;
                    core->pools.push_back(made_pool);
                }
            }
            if (made.uniforms != VK_NULL_HANDLE)
            {
                VkDescriptorBufferInfo range{made.buffer, 0, kUniformRange};
                VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                write.dstSet = made.uniforms;
                write.dstBinding = 0;
                write.descriptorCount = 1;
                write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
                write.pBufferInfo = &range;
                vkUpdateDescriptorSets(core->device, 1, &write, 0, nullptr);
            }
            pages.push_back(made);
            page = static_cast<int>(pages.size()) - 1;
        }
        Page &taken = pages[page];
        taken.inUse = true;
        taken.used = bytes;
        return {taken.mapped, taken.buffer, 0, taken.uniforms};
    }

    void Context::Upload(Texture &texture, int x, int y, int width, int height, const uint8_t *pixels)
    {
        if (texture.image == VK_NULL_HANDLE || width <= 0 || height <= 0)
            return;
        Begin();
        const size_t bytes = static_cast<size_t>(width) * height * 4u;
        const Span span = Allocate(bytes, 4u);
        std::memcpy(span.cpu, pixels, bytes);
        Transition(texture, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkBufferImageCopy region{};
        region.bufferOffset = span.offset;
        region.imageSubresource = {aspectOf(texture), 0, 0, 1};
        region.imageOffset = {x, y, 0};
        region.imageExtent = {static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1u};
        vkCmdCopyBufferToImage(commands, span.buffer, texture.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    }

    void Context::Read(Texture &texture, int x, int y, int width, int height, uint8_t *out, int rowPixels)
    {
        if (texture.image == VK_NULL_HANDLE || width <= 0 || height <= 0)
            return;
        const size_t bytes = static_cast<size_t>(width) * height * 4u;
        if (readSize < bytes)
        {
            if (readBuffer != VK_NULL_HANDLE)
            {
                core->WaitForAll();
                vkUnmapMemory(core->device, readMemory);
                vkDestroyBuffer(core->device, readBuffer, nullptr);
                vkFreeMemory(core->device, readMemory, nullptr);
                readBuffer = VK_NULL_HANDLE;
            }
            readSize = std::max(bytes, static_cast<size_t>(1024u * 1024u));
            VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            info.size = readSize;
            info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            VkMemoryRequirements needs{};
            void *mapped = nullptr;
            if (failed(vkCreateBuffer(core->device, &info, nullptr, &readBuffer), "a read-back buffer"))
            {
                readSize = 0;
                return;
            }
            vkGetBufferMemoryRequirements(core->device, readBuffer, &needs);
            VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            allocation.allocationSize = needs.size;
            allocation.memoryTypeIndex = core->MemoryType(needs.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            if (failed(vkAllocateMemory(core->device, &allocation, nullptr, &readMemory), "a read-back buffer") ||
                failed(vkBindBufferMemory(core->device, readBuffer, readMemory, 0), "a read-back buffer") ||
                failed(vkMapMemory(core->device, readMemory, 0, VK_WHOLE_SIZE, 0, &mapped), "a read-back buffer"))
            {
                readSize = 0;
                return;
            }
            readMapped = static_cast<uint8_t *>(mapped);
        }
        Begin();
        Transition(texture, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy region{};
        region.imageSubresource = {aspectOf(texture), 0, 0, 1};
        region.imageOffset = {x, y, 0};
        region.imageExtent = {static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1u};
        vkCmdCopyImageToBuffer(commands, texture.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readBuffer, 1, &region);
        core->Wait(Submit());
        for (int row = 0; row < height; ++row)
            std::memcpy(out + static_cast<size_t>(row) * rowPixels * 4u, readMapped + static_cast<size_t>(row) * width * 4u,
                        static_cast<size_t>(width) * 4u);
    }

    void Context::Target(Texture *wantedColour, Texture *wantedDepth, int width, int height)
    {
        Begin();
        const VkImage colourWanted = wantedColour ? wantedColour->image : VK_NULL_HANDLE;
        const VkImage depthWanted = wantedDepth ? wantedDepth->image : VK_NULL_HANDLE;
        if (colourWanted != colourImage || depthWanted != depthImage || width != targetWidth || height != targetHeight)
            EndRendering();
        colour = wantedColour;
        depth = wantedDepth;
        colourImage = colourWanted;
        depthImage = depthWanted;
        targetWidth = width;
        targetHeight = height;
        Scissor(0, 0, width, height);
    }

    void Context::Scissor(int x, int y, int width, int height)
    {
        // Vulkan takes no rectangle that leaves the target or starts
        // before it.
        const int left = std::clamp(x, 0, targetWidth), top = std::clamp(y, 0, targetHeight);
        const int right = std::clamp(x + width, left, targetWidth), bottom = std::clamp(y + height, top, targetHeight);
        scissor.offset = {left, top};
        scissor.extent = {static_cast<uint32_t>(right - left), static_cast<uint32_t>(bottom - top)};
    }

    void Context::EnsureRendering()
    {
        if (rendering)
            return;
        if (colour)
            Transition(*colour, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        if (depth)
            Transition(*depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
        VkRenderingAttachmentInfo colourAt{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO}, depthAt{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        if (colour)
        {
            colourAt.imageView = colour->view;
            colourAt.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            colourAt.loadOp = clearFirst ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
            colourAt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            colourAt.clearValue.color = {{0.0f, 0.0f, 0.0f, 1.0f}};
        }
        if (depth)
        {
            depthAt.imageView = depth->view;
            depthAt.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            depthAt.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
            depthAt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        }
        clearFirst = false;
        VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
        info.renderArea = {{0, 0}, {static_cast<uint32_t>(targetWidth), static_cast<uint32_t>(targetHeight)}};
        info.layerCount = 1;
        info.colorAttachmentCount = colour ? 1u : 0u;
        info.pColorAttachments = &colourAt;
        info.pDepthAttachment = depth ? &depthAt : nullptr;
        vkCmdBeginRendering(commands, &info);
        const VkViewport viewport{0.0f, 0.0f, static_cast<float>(targetWidth), static_cast<float>(targetHeight), 0.0f, 1.0f};
        vkCmdSetViewport(commands, 0, 1, &viewport);
        rendering = true;
    }

    void Context::Fill(const PipelineKey &key, Texture &source, bool linear, const void *uniforms)
    {
        const VkPipeline pipeline = core->Pipeline(key);
        if (pipeline == VK_NULL_HANDLE || source.image == VK_NULL_HANDLE)
            return;
        MakeSampled(source);
        const Span span = Allocate(kUniformRange, static_cast<size_t>(core->uniformAlignment));
        std::memcpy(span.cpu, uniforms, 64);
        EnsureRendering();
        vkCmdSetScissor(commands, 0, 1, &scissor);
        vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        const VkDescriptorSet sets[2] = {span.uniforms, source.sets[linear ? 1 : 0]};
        const uint32_t offset = static_cast<uint32_t>(span.offset);
        vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, core->pipelineLayout, 0, 2, sets, 1, &offset);
        vkCmdDraw(commands, 4, 1, 0, 0);
    }

    void Context::Copy(Texture &to, int toX, int toY, Texture &from, int x, int y, int width, int height)
    {
        if (to.image == VK_NULL_HANDLE || from.image == VK_NULL_HANDLE || width <= 0 || height <= 0)
            return;
        Begin();
        Transition(from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        Transition(to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkImageCopy region{};
        region.srcSubresource = {aspectOf(from), 0, 0, 1};
        region.srcOffset = {x, y, 0};
        region.dstSubresource = {aspectOf(to), 0, 0, 1};
        region.dstOffset = {toX, toY, 0};
        region.extent = {static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1u};
        vkCmdCopyImage(commands, from.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    }

    void Context::Clear(Texture &texture, float red, float green, float blue, float alpha)
    {
        if (texture.image == VK_NULL_HANDLE)
            return;
        Begin();
        Transition(texture, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        const VkImageSubresourceRange all{aspectOf(texture), 0, 1, 0, 1};
        if (texture.kind == TextureKind::Depth)
        {
            const VkClearDepthStencilValue value{0.0f, 0};
            vkCmdClearDepthStencilImage(commands, texture.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &value, 1, &all);
        }
        else
        {
            const VkClearColorValue value{{red, green, blue, alpha}};
            vkCmdClearColorImage(commands, texture.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &value, 1, &all);
        }
    }

    void Context::SetVertices(const void *vertices, size_t bytes, size_t)
    {
        Begin();
        const Span span = Allocate(std::max<size_t>(bytes, 4u), 4u);
        std::memcpy(span.cpu, vertices, bytes);
        vkCmdBindVertexBuffers(commands, 0, 1, &span.buffer, &span.offset);
    }

    void Context::DrawTriangles(const PipelineKey &key, Texture &texture, Texture &frame, bool linear, const void *uniforms, size_t first, size_t count)
    {
        const VkPipeline pipeline = core->Pipeline(key);
        if (pipeline == VK_NULL_HANDLE)
            return;
        MakeSampled(texture);
        MakeSampled(frame);
        const Span span = Allocate(kUniformRange, static_cast<size_t>(core->uniformAlignment));
        std::memcpy(span.cpu, uniforms, 192);
        EnsureRendering();
        vkCmdSetScissor(commands, 0, 1, &scissor);
        vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        const VkDescriptorSet sets[3] = {span.uniforms, texture.sets[linear ? 1 : 0], core->FrameSet(frame)};
        const uint32_t offset = static_cast<uint32_t>(span.offset);
        vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, core->pipelineLayout, 0, 3, sets, 1, &offset);
        vkCmdDraw(commands, static_cast<uint32_t>(count), 1, static_cast<uint32_t>(first), 0);
    }
}

#endif
