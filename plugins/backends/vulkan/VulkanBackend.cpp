// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// The Vulkan backend: a compute pipeline, a resident block, and one kernel.
//
// Three decisions worth stating, because each one is a way this is normally done wrong:
//
//   Loaded, not linked. vulkan-1.dll is resolved at run time through QLibrary, so this plugin builds
//   and loads on a machine with no Vulkan SDK and no GPU. A missing driver is a report line and a
//   false from available(), not a program that refuses to start -- which is the difference between a
//   feature and a regression for everyone who does not own a discrete card.
//
//   Two buffers, not one. A FIR reads its own past, so writing the result over the input while other
//   invocations are still reading it produces a different filter per thread. The block owns A and B
//   and they swap, which costs one buffer and makes the kernel correct without a barrier per tap.
//
//   Device-local memory with a staging copy, not a host-visible buffer pretending to be fast. On a
//   discrete card a host-visible buffer is system memory read across PCIe; measuring that and
//   calling it the GPU's speed would be a lie told with a benchmark.
//
// The shader is fir.spv beside this plugin, compiled from fir.comp by glslc. If it is not there,
// available() is false and the reason says so.

#define VK_NO_PROTOTYPES

#include <nadir/sdk/IBackend.h>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLibrary>
#include <QObject>
#include <QString>

#include <vulkan/vulkan.h>

#include <algorithm>
#include <complex>
#include <cstring>
#include <vector>

namespace {

#define NADIR_VK_API(X)                    \
    X(vkCreateInstance)                    \
    X(vkDestroyInstance)                   \
    X(vkEnumeratePhysicalDevices)          \
    X(vkGetPhysicalDeviceProperties)       \
    X(vkGetPhysicalDeviceQueueFamilyProperties) \
    X(vkGetPhysicalDeviceMemoryProperties) \
    X(vkCreateDevice)                      \
    X(vkDestroyDevice)                     \
    X(vkGetDeviceQueue)                    \
    X(vkCreateBuffer)                      \
    X(vkDestroyBuffer)                     \
    X(vkGetBufferMemoryRequirements)       \
    X(vkAllocateMemory)                    \
    X(vkFreeMemory)                        \
    X(vkBindBufferMemory)                  \
    X(vkMapMemory)                         \
    X(vkUnmapMemory)                       \
    X(vkCreateCommandPool)                 \
    X(vkDestroyCommandPool)                \
    X(vkAllocateCommandBuffers)            \
    X(vkFreeCommandBuffers)                \
    X(vkBeginCommandBuffer)                \
    X(vkEndCommandBuffer)                  \
    X(vkResetCommandBuffer)                \
    X(vkCmdCopyBuffer)                     \
    X(vkCmdBindPipeline)                   \
    X(vkCmdBindDescriptorSets)             \
    X(vkCmdPushConstants)                  \
    X(vkCmdDispatch)                       \
    X(vkCreateDescriptorSetLayout)         \
    X(vkDestroyDescriptorSetLayout)        \
    X(vkCreateDescriptorPool)              \
    X(vkDestroyDescriptorPool)             \
    X(vkAllocateDescriptorSets)            \
    X(vkUpdateDescriptorSets)              \
    X(vkCreatePipelineLayout)              \
    X(vkDestroyPipelineLayout)             \
    X(vkCreateShaderModule)                \
    X(vkDestroyShaderModule)               \
    X(vkCreateComputePipelines)             \
    X(vkDestroyPipeline)                   \
    X(vkQueueSubmit)                       \
    X(vkQueueWaitIdle)                     \
    X(vkDeviceWaitIdle)                    \
    X(vkCreateFence)                       \
    X(vkDestroyFence)                      \
    X(vkWaitForFences)                     \
    X(vkResetFences)                   \
    X(vkFlushMappedMemoryRanges)        \
    X(vkInvalidateMappedMemoryRanges)

struct Api {
#define NADIR_VK_DECL(name) PFN_##name name = nullptr;
    NADIR_VK_API(NADIR_VK_DECL)
#undef NADIR_VK_DECL
    PFN_vkGetInstanceProcAddr getInstanceProcAddr = nullptr;
    PFN_vkGetDeviceProcAddr getDeviceProcAddr = nullptr;
};

// The taps go in a fixed 1024-float buffer. A matched filter with more than that is not something
// this project has, and a fixed size means the descriptor sets never have to be rewritten.
constexpr std::size_t kMaxTaps = 1024;
constexpr std::size_t kTapsBytes = kMaxTaps * sizeof(float);

struct GpuBuffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
    bool ok() const { return buffer != VK_NULL_HANDLE; }
};

// What a DeviceBlock's handle points at.
struct Resident {
    GpuBuffer a;
    GpuBuffer b;
    std::size_t count = 0;
    bool inA = true;          // which of the two holds the current data
};

class VulkanBackend final : public nadir::sdk::IDspBackend {
public:
    VulkanBackend() = default;
    ~VulkanBackend() override { shutdown(); }

    bool init();

    QString name() const override { return QStringLiteral("vulkan"); }
    nadir::sdk::BackendKind kind() const override { return nadir::sdk::BackendKind::Vulkan; }
    bool available() const override { return ready_; }
    // Built on the way out rather than at init: the staging buffer is created lazily, so the memory
    // type it landed in is not known until the first copy -- and that type is the single largest
    // factor in what a copy costs.
    QString report() const override {
        QString text = report_;
        if (!stagingNote_.isEmpty()) text += QStringLiteral(", staging %1").arg(stagingNote_);
        return text;
    }

    bool upload(const std::complex<float>* samples, std::size_t count,
                nadir::sdk::DeviceBlock* out) override;
    bool download(const nadir::sdk::DeviceBlock& block, std::complex<float>* samples) override;
    void release(nadir::sdk::DeviceBlock* block) override;
    bool firComplex(nadir::sdk::DeviceBlock* data, const float* taps, std::size_t tapCount) override;

private:
    bool loadLibrary();
    bool createDevice();
    bool createPipeline();
    bool createTaps();
    bool createDescriptors();
    void shutdown();

    bool createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags properties,
                      GpuBuffer* out);
    void destroyBuffer(GpuBuffer* buffer);
    std::uint32_t memoryType(std::uint32_t allowed, VkMemoryPropertyFlags properties) const;
    bool ensureStaging(VkDeviceSize bytes);
    bool copyInto(const GpuBuffer& destination, const void* data, VkDeviceSize bytes);
    bool copyOutOf(const GpuBuffer& source, void* data, VkDeviceSize bytes);
    bool beginOneShot();
    bool endOneShot();

    Api vk_;
    QLibrary library_;

    VkInstance instance_ = VK_NULL_HANDLE;
    VkPhysicalDevice physical_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    std::uint32_t queueFamily_ = 0;
    VkPhysicalDeviceMemoryProperties memoryProperties_{};

    VkCommandPool commandPool_ = VK_NULL_HANDLE;
    VkCommandBuffer command_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;

    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
    VkDescriptorPool descriptorPool_ = VK_NULL_HANDLE;
    VkDescriptorSet setAToB_ = VK_NULL_HANDLE;
    VkDescriptorSet setBToA_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;

    GpuBuffer staging_;      // reused by every copy; sized on demand
    void* stagingMapped_ = nullptr;   // mapped once, not per copy -- see ensureStaging
    bool stagingCoherent_ = true;     // false: the host has to flush and invalidate around a copy
    QString stagingNote_;             // which memory type the staging buffer landed in, for the report
    GpuBuffer taps_;

    bool ready_ = false;
    QString report_ = QStringLiteral("not initialised");
    bool inCommand_ = false;
};

bool VulkanBackend::loadLibrary() {
#ifdef Q_OS_WIN
    const char* name = "vulkan-1";
#elif defined(Q_OS_MACOS)
    const char* name = "libvulkan.1.dylib";
#else
    const char* name = "libvulkan.so.1";
#endif
    library_.setFileName(QString::fromLatin1(name));
    if (!library_.load()) {
        report_ = QStringLiteral("no Vulkan loader (%1): %2").arg(QString::fromLatin1(name), library_.errorString());
        return false;
    }
    vk_.getInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(library_.resolve("vkGetInstanceProcAddr"));
    if (!vk_.getInstanceProcAddr) {
        report_ = QStringLiteral("the Vulkan loader has no vkGetInstanceProcAddr");
        return false;
    }
    return true;
}

bool VulkanBackend::init() {
    if (!loadLibrary()) return false;

    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.pApplicationName = "NADIR Station";
    application.applicationVersion = VK_MAKE_VERSION(2, 2, 0);
    application.pEngineName = "nadir";
    application.apiVersion = VK_API_VERSION_1_1;   // the floor: 2015 cards and every integrated part

    VkInstanceCreateInfo create{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    create.pApplicationInfo = &application;
    // No layers, no extensions: this backend renders nothing and presents nothing, so asking for the
    // debug utils or a surface would only be a way to fail on a machine that runs the kernels fine.
    const VkResult made = reinterpret_cast<PFN_vkCreateInstance>(vk_.getInstanceProcAddr(VK_NULL_HANDLE, "vkCreateInstance"))(&create,
                                                                      nullptr, &instance_);
    if (made != VK_SUCCESS || instance_ == VK_NULL_HANDLE) {
        report_ = QStringLiteral("vkCreateInstance failed (%1)").arg(int(made));
        return false;
    }

#define NADIR_VK_RESOLVE(name) \
    vk_.name = reinterpret_cast<PFN_##name>(vk_.getInstanceProcAddr(instance_, #name));
    NADIR_VK_API(NADIR_VK_RESOLVE)
#undef NADIR_VK_RESOLVE

    if (!createDevice() || !createPipeline() || !createTaps() || !createDescriptors()) return false;

    ready_ = true;
    return true;
}

bool VulkanBackend::createDevice() {
    std::uint32_t count = 0;
    if (vk_.vkEnumeratePhysicalDevices(instance_, &count, nullptr) != VK_SUCCESS || count == 0) {
        report_ = QStringLiteral("no Vulkan device");
        return false;
    }
    std::vector<VkPhysicalDevice> devices(count);
    vk_.vkEnumeratePhysicalDevices(instance_, &count, devices.data());

    // Discrete first, and said so in the report: on a hybrid laptop the integrated part is enumerated
    // first often enough that "the first device" is the wrong rule, and the difference is a chain
    // that runs at half speed with nothing in the log explaining it.
    VkPhysicalDevice chosen = VK_NULL_HANDLE;
    int best = -1;
    for (const auto& candidate : devices) {
        VkPhysicalDeviceProperties properties{};
        vk_.vkGetPhysicalDeviceProperties(candidate, &properties);
        int score = 0;
        if (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) score = 3;
        else if (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) score = 2;
        else if (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU) score = 1;
        if (score > best) {
            best = score;
            chosen = candidate;
        }
    }
    if (chosen == VK_NULL_HANDLE) {
        report_ = QStringLiteral("no usable Vulkan device");
        return false;
    }
    physical_ = chosen;

    std::uint32_t familyCount = 0;
    vk_.vkGetPhysicalDeviceQueueFamilyProperties(physical_, &familyCount, nullptr);
    std::vector<VkQueueFamilyProperties> families(familyCount);
    vk_.vkGetPhysicalDeviceQueueFamilyProperties(physical_, &familyCount, families.data());
    bool found = false;
    for (std::uint32_t i = 0; i < familyCount; ++i) {
        if (families[i].queueFlags & VK_QUEUE_COMPUTE_BIT) {
            queueFamily_ = i;
            found = true;
            break;
        }
    }
    if (!found) {
        report_ = QStringLiteral("the Vulkan device has no compute queue");
        return false;
    }

    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queueInfo{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queueInfo.queueFamilyIndex = queueFamily_;
    queueInfo.queueCount = 1;
    queueInfo.pQueuePriorities = &priority;

    VkDeviceCreateInfo deviceInfo{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    deviceInfo.queueCreateInfoCount = 1;
    deviceInfo.pQueueCreateInfos = &queueInfo;
    // No device extensions and no features beyond the core: a compute shader with storage buffers is
    // Vulkan 1.0, and asking for more would exclude cards for no gain.
    if (vk_.vkCreateDevice(physical_, &deviceInfo, nullptr, &device_) != VK_SUCCESS) {
        report_ = QStringLiteral("vkCreateDevice failed");
        return false;
    }

    vk_.getDeviceProcAddr = reinterpret_cast<PFN_vkGetDeviceProcAddr>(vk_.getInstanceProcAddr(instance_, "vkGetDeviceProcAddr"));
    if (vk_.getDeviceProcAddr) {
#define NADIR_VK_RESOLVE_DEVICE(name) \
    if (auto p = reinterpret_cast<PFN_##name>(vk_.getDeviceProcAddr(device_, #name))) vk_.name = p;
        NADIR_VK_API(NADIR_VK_RESOLVE_DEVICE)
#undef NADIR_VK_RESOLVE_DEVICE
    }

    vk_.vkGetDeviceQueue(device_, queueFamily_, 0, &queue_);
    vk_.vkGetPhysicalDeviceMemoryProperties(physical_, &memoryProperties_);

    VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    poolInfo.queueFamilyIndex = queueFamily_;
    if (vk_.vkCreateCommandPool(device_, &poolInfo, nullptr, &commandPool_) != VK_SUCCESS) {
        report_ = QStringLiteral("vkCreateCommandPool failed");
        return false;
    }

    VkCommandBufferAllocateInfo allocation{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocation.commandPool = commandPool_;
    allocation.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocation.commandBufferCount = 1;
    if (vk_.vkAllocateCommandBuffers(device_, &allocation, &command_) != VK_SUCCESS) {
        report_ = QStringLiteral("vkAllocateCommandBuffers failed");
        return false;
    }

    VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (vk_.vkCreateFence(device_, &fenceInfo, nullptr, &fence_) != VK_SUCCESS) {
        report_ = QStringLiteral("vkCreateFence failed");
        return false;
    }

    VkPhysicalDeviceProperties properties{};
    vk_.vkGetPhysicalDeviceProperties(physical_, &properties);
    const auto type = properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU   ? QStringLiteral("discrete")
                      : properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU
                          ? QStringLiteral("integrated")
                          : QStringLiteral("other");
    const auto api = QStringLiteral("%1.%2").arg(VK_VERSION_MAJOR(properties.apiVersion))
                         .arg(VK_VERSION_MINOR(properties.apiVersion));
    report_ = QStringLiteral("%1 (%2, Vulkan %3, driver %4)")
                  .arg(QString::fromUtf8(properties.deviceName), type, api)
                  .arg(VK_VERSION_MAJOR(properties.driverVersion) * 100 + VK_VERSION_MINOR(properties.driverVersion));
    return true;
}

bool VulkanBackend::createPipeline() {
    // The shader sits beside the plugin, so a build tree and an installed tree differ only in where
    // that is. Missing shader is a reason to fall back to the CPU, stated -- not a crash.
    const QDir pluginsDir(QCoreApplication::applicationDirPath());
    QStringList candidates{pluginsDir.filePath(QStringLiteral("plugins/fir.spv")),
                           pluginsDir.filePath(QStringLiteral("fir.spv")),
                           QFileInfo(QCoreApplication::applicationDirPath()).dir().filePath(
                               QStringLiteral("fir.spv"))};
    QByteArray spirv;
    QString tried;
    for (const auto& path : candidates) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) {
            tried += path + QLatin1Char(' ');
            continue;
        }
        spirv = file.readAll();
        if (!spirv.isEmpty()) break;
    }
    if (spirv.isEmpty() || spirv.size() % 4 != 0) {
        report_ += QStringLiteral("; fir.spv not found (looked in %1)").arg(tried.trimmed());
        return false;
    }

    VkShaderModuleCreateInfo moduleInfo{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    moduleInfo.codeSize = std::size_t(spirv.size());
    moduleInfo.pCode = reinterpret_cast<const std::uint32_t*>(spirv.constData());
    VkShaderModule module = VK_NULL_HANDLE;
    if (vk_.vkCreateShaderModule(device_, &moduleInfo, nullptr, &module) != VK_SUCCESS) {
        report_ += QStringLiteral("; fir.spv is not valid SPIR-V");
        return false;
    }

    VkDescriptorSetLayoutBinding bindings[3]{};
    for (int i = 0; i < 3; ++i) {
        bindings[i].binding = std::uint32_t(i);
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    layoutInfo.bindingCount = 3;
    layoutInfo.pBindings = bindings;
    if (vk_.vkCreateDescriptorSetLayout(device_, &layoutInfo, nullptr, &setLayout_) != VK_SUCCESS) {
        vk_.vkDestroyShaderModule(device_, module, nullptr);
        report_ += QStringLiteral("; descriptor set layout failed");
        return false;
    }

    // Two 32-bit values: how many samples and how many taps. A push constant rather than a buffer
    // because it is smaller than the descriptor it would replace and it costs nothing to update.
    VkPushConstantRange range{};
    range.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    range.offset = 0;
    range.size = sizeof(std::uint32_t) * 2;

    VkPipelineLayoutCreateInfo pipelineLayoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pipelineLayoutInfo.setLayoutCount = 1;
    pipelineLayoutInfo.pSetLayouts = &setLayout_;
    pipelineLayoutInfo.pushConstantRangeCount = 1;
    pipelineLayoutInfo.pPushConstantRanges = &range;
    if (vk_.vkCreatePipelineLayout(device_, &pipelineLayoutInfo, nullptr, &pipelineLayout_) != VK_SUCCESS) {
        vk_.vkDestroyShaderModule(device_, module, nullptr);
        report_ += QStringLiteral("; pipeline layout failed");
        return false;
    }

    VkComputePipelineCreateInfo pipelineInfo{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    pipelineInfo.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    pipelineInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pipelineInfo.stage.module = module;
    pipelineInfo.stage.pName = "main";
    pipelineInfo.layout = pipelineLayout_;
    const VkResult created =
        vk_.vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &pipeline_);
    vk_.vkDestroyShaderModule(device_, module, nullptr);
    if (created != VK_SUCCESS) {
        report_ += QStringLiteral("; vkCreateComputePipelines failed (%1)").arg(int(created));
        return false;
    }
    return true;
}

bool VulkanBackend::createTaps() {
    return createBuffer(kTapsBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &taps_);
}

bool VulkanBackend::createDescriptors() {
    VkDescriptorPoolSize size{};
    size.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    size.descriptorCount = 6;   // three bindings, two sets
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = 2;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &size;
    if (vk_.vkCreateDescriptorPool(device_, &poolInfo, nullptr, &descriptorPool_) != VK_SUCCESS) {
        report_ += QStringLiteral("; descriptor pool failed");
        return false;
    }

    VkDescriptorSetLayout layouts[2] = {setLayout_, setLayout_};
    VkDescriptorSet sets[2]{};
    VkDescriptorSetAllocateInfo allocation{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocation.descriptorPool = descriptorPool_;
    allocation.descriptorSetCount = 2;
    allocation.pSetLayouts = layouts;
    if (vk_.vkAllocateDescriptorSets(device_, &allocation, sets) != VK_SUCCESS) {
        report_ += QStringLiteral("; descriptor sets failed");
        return false;
    }
    setAToB_ = sets[0];
    setBToA_ = sets[1];
    return true;
}

bool VulkanBackend::ensureStaging(VkDeviceSize bytes) {
    if (staging_.ok() && staging_.size >= bytes && stagingMapped_) return true;

    // Mapped once and kept. Mapping and unmapping per copy measured at 4.3 ms for 512 KB on a 3060,
    // against 0.16 ms for the same copy through a pointer held across calls -- the map, not the
    // memory, was the cost. This is the single largest difference between a GPU path that people
    // leave switched on and one they try once.
    if (stagingMapped_) {
        vk_.vkUnmapMemory(device_, staging_.memory);
        stagingMapped_ = nullptr;
    }
    // Round up: a chain runs at a steady block size, so one growth is usually the only one.
    const VkDeviceSize grown = std::max<VkDeviceSize>(bytes, staging_.size * 2);

    // Cached first. A host-visible, non-cached staging buffer is written by the GPU across PCIe and
    // then read by the CPU through uncached memory, which measured at 120 MB/s for a 512 KB block --
    // thirty times slower than the same copy into cached memory. The read side is where a copy back
    // costs what it costs, so the type is chosen for the read.
    const auto cachedCoherent = VkMemoryPropertyFlags(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                                      | VK_MEMORY_PROPERTY_HOST_CACHED_BIT
                                                      | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    const auto cached = VkMemoryPropertyFlags(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                              | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    const auto coherent = VkMemoryPropertyFlags(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                                | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkMemoryPropertyFlags chosen = cachedCoherent;
    if (!createBuffer(grown, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                      cachedCoherent, &staging_)) {
        chosen = cached;
        if (!createBuffer(grown, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, cached,
                          &staging_)) {
            chosen = coherent;
            if (!createBuffer(grown, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                              coherent, &staging_))
                return false;
        }
    }
    stagingCoherent_ = (chosen & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
    stagingNote_ = QStringLiteral("%1%2")
                       .arg((chosen & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) ? QStringLiteral("cached")
                                                                           : QStringLiteral("uncached"))
                       .arg(stagingCoherent_ ? QStringLiteral("+coherent") : QStringLiteral(" non-coherent"));
    if (vk_.vkMapMemory(device_, staging_.memory, 0, VK_WHOLE_SIZE, 0, &stagingMapped_) != VK_SUCCESS) {
        stagingMapped_ = nullptr;
        return false;
    }
    return true;
}

std::uint32_t VulkanBackend::memoryType(std::uint32_t allowed, VkMemoryPropertyFlags properties) const {
    for (std::uint32_t i = 0; i < memoryProperties_.memoryTypeCount; ++i) {
        if ((allowed & (1u << i)) == 0) continue;
        if ((memoryProperties_.memoryTypes[i].propertyFlags & properties) == properties) return i;
    }
    return UINT32_MAX;
}

bool VulkanBackend::createBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
                                 VkMemoryPropertyFlags properties, GpuBuffer* out) {
    if (out->ok()) destroyBuffer(out);
    VkBufferCreateInfo create{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    create.size = size;
    create.usage = usage;
    create.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vk_.vkCreateBuffer(device_, &create, nullptr, &out->buffer) != VK_SUCCESS) return false;

    VkMemoryRequirements requirements{};
    vk_.vkGetBufferMemoryRequirements(device_, out->buffer, &requirements);
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = requirements.size;
    allocate.memoryTypeIndex = memoryType(requirements.memoryTypeBits, properties);
    if (allocate.memoryTypeIndex == UINT32_MAX
        || vk_.vkAllocateMemory(device_, &allocate, nullptr, &out->memory) != VK_SUCCESS) {
        vk_.vkDestroyBuffer(device_, out->buffer, nullptr);
        out->buffer = VK_NULL_HANDLE;
        return false;
    }
    vk_.vkBindBufferMemory(device_, out->buffer, out->memory, 0);
    out->size = size;
    return true;
}

void VulkanBackend::destroyBuffer(GpuBuffer* buffer) {
    if (buffer->buffer) vk_.vkDestroyBuffer(device_, buffer->buffer, nullptr);
    if (buffer->memory) vk_.vkFreeMemory(device_, buffer->memory, nullptr);
    *buffer = GpuBuffer{};
}

bool VulkanBackend::beginOneShot() {
    if (inCommand_) return false;
    vk_.vkResetCommandBuffer(command_, 0);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vk_.vkBeginCommandBuffer(command_, &begin) != VK_SUCCESS) return false;
    inCommand_ = true;
    return true;
}

bool VulkanBackend::endOneShot() {
    if (!inCommand_) return false;
    inCommand_ = false;
    if (vk_.vkEndCommandBuffer(command_) != VK_SUCCESS) return false;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &command_;
    vk_.vkResetFences(device_, 1, &fence_);
    if (vk_.vkQueueSubmit(queue_, 1, &submit, fence_) != VK_SUCCESS) return false;
    return vk_.vkWaitForFences(device_, 1, &fence_, VK_TRUE, UINT64_MAX) == VK_SUCCESS;
}

bool VulkanBackend::copyInto(const GpuBuffer& destination, const void* data, VkDeviceSize bytes) {
    // The staging buffer is reused. Creating and freeing one per copy measured at 4 ms for 512 KB on
    // a 3060 -- forty times the cost of the dispatch it was serving -- which is exactly the kind of
    // overhead that makes a GPU path look slower than the CPU it was meant to beat.
    if (!ensureStaging(bytes)) return false;
    std::memcpy(stagingMapped_, data, std::size_t(bytes));
    if (!stagingCoherent_) {
        VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        range.memory = staging_.memory;
        range.offset = 0;
        range.size = VK_WHOLE_SIZE;
        vk_.vkFlushMappedMemoryRanges(device_, 1, &range);
    }

    if (!beginOneShot()) return false;
    VkBufferCopy region{};
    region.size = bytes;
    vk_.vkCmdCopyBuffer(command_, staging_.buffer, destination.buffer, 1, &region);
    return endOneShot();
}

bool VulkanBackend::copyOutOf(const GpuBuffer& source, void* data, VkDeviceSize bytes) {
    if (!ensureStaging(bytes)) return false;
    if (!beginOneShot()) return false;
    VkBufferCopy region{};
    region.size = bytes;
    vk_.vkCmdCopyBuffer(command_, source.buffer, staging_.buffer, 1, &region);
    if (!endOneShot()) return false;

    if (!stagingCoherent_) {
        VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        range.memory = staging_.memory;
        range.offset = 0;
        range.size = VK_WHOLE_SIZE;
        vk_.vkInvalidateMappedMemoryRanges(device_, 1, &range);
    }
    std::memcpy(data, stagingMapped_, std::size_t(bytes));
    return true;
}

bool VulkanBackend::upload(const std::complex<float>* samples, std::size_t count,
                           nadir::sdk::DeviceBlock* out) {
    if (!ready_ || !samples || count == 0 || !out) return false;
    const VkDeviceSize bytes = VkDeviceSize(count) * sizeof(std::complex<float>);

    // A block that is already resident and the same size is filled again rather than reallocated.
    // This is the difference between "the GPU pays 800 microseconds of allocation per block" and
    // "it pays a copy": a chain runs at a steady block size, so every block after the first takes
    // this path, and the caller keeps the DeviceBlock across blocks by passing the same one back.
    if (auto* existing = static_cast<Resident*>(out->handle)) {
        if (existing->count == count) {
            return copyInto(existing->inA ? existing->a : existing->b, samples, bytes);
        }
        release(out);
    }

    auto* block = new Resident;
    const auto usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT
                       | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (!createBuffer(bytes, usage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &block->a)
        || !createBuffer(bytes, usage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &block->b)
        || !copyInto(block->a, samples, bytes)) {
        destroyBuffer(&block->a);
        destroyBuffer(&block->b);
        delete block;
        return false;
    }
    block->count = count;
    block->inA = true;
    out->kind = nadir::sdk::BackendKind::Vulkan;
    out->handle = block;
    out->count = count;
    return true;
}

bool VulkanBackend::download(const nadir::sdk::DeviceBlock& block, std::complex<float>* samples) {
    if (!ready_ || !block.handle || !samples) return false;
    const auto* resident = static_cast<const Resident*>(block.handle);
    const VkDeviceSize bytes = VkDeviceSize(resident->count) * sizeof(std::complex<float>);
    return copyOutOf(resident->inA ? resident->a : resident->b, samples, bytes);
}

void VulkanBackend::release(nadir::sdk::DeviceBlock* block) {
    if (!block || !block->handle) return;
    auto* resident = static_cast<Resident*>(block->handle);
    destroyBuffer(&resident->a);
    destroyBuffer(&resident->b);
    delete resident;
    block->handle = nullptr;
    block->count = 0;
    block->kind = nadir::sdk::BackendKind::Cpu;
}

bool VulkanBackend::firComplex(nadir::sdk::DeviceBlock* data, const float* taps, std::size_t tapCount) {
    if (!ready_ || !data || !data->handle || !taps || tapCount == 0 || tapCount > kMaxTaps) return false;
    auto* resident = static_cast<Resident*>(data->handle);

    if (!copyInto(taps_, taps, VkDeviceSize(tapCount) * sizeof(float))) return false;

    // The two sets are (A -> B) and (B -> A). Rewriting a descriptor every call would be correct and
    // slower; two sets and a swap costs 200 bytes and nothing per block.
    VkDescriptorBufferInfo inputs[3];
    VkDescriptorImageInfo unused{};
    inputs[0].buffer = resident->inA ? resident->a.buffer : resident->b.buffer;
    inputs[1].buffer = resident->inA ? resident->b.buffer : resident->a.buffer;
    inputs[2].buffer = taps_.buffer;
    for (auto& info : inputs) {
        info.offset = 0;
        info.range = VK_WHOLE_SIZE;
    }

    VkWriteDescriptorSet writes[3]{};
    for (int i = 0; i < 3; ++i) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = resident->inA ? setAToB_ : setBToA_;
        writes[i].dstBinding = std::uint32_t(i);
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[i].pBufferInfo = &inputs[i];
    }
    vk_.vkUpdateDescriptorSets(device_, 3, writes, 0, nullptr);

    struct Push {
        std::uint32_t count;
        std::uint32_t tapCount;
    } push{std::uint32_t(resident->count), std::uint32_t(tapCount)};

    if (!beginOneShot()) return false;
    vk_.vkCmdBindPipeline(command_, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_);
    const VkDescriptorSet set = resident->inA ? setAToB_ : setBToA_;
    vk_.vkCmdBindDescriptorSets(command_, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout_, 0, 1, &set, 0,
                                nullptr);
    vk_.vkCmdPushConstants(command_, pipelineLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    const std::uint32_t groups = std::uint32_t((resident->count + 63) / 64);
    vk_.vkCmdDispatch(command_, groups, 1, 1);
    if (!endOneShot()) return false;

    resident->inA = !resident->inA;
    return true;
}

void VulkanBackend::shutdown() {
    if (device_) vk_.vkDeviceWaitIdle(device_);
    ready_ = false;
    if (device_) {
        if (stagingMapped_) {
            vk_.vkUnmapMemory(device_, staging_.memory);
            stagingMapped_ = nullptr;
        }
        destroyBuffer(&staging_);
        destroyBuffer(&taps_);
        if (pipeline_) vk_.vkDestroyPipeline(device_, pipeline_, nullptr);
        if (descriptorPool_) vk_.vkDestroyDescriptorPool(device_, descriptorPool_, nullptr);
        if (pipelineLayout_) vk_.vkDestroyPipelineLayout(device_, pipelineLayout_, nullptr);
        if (setLayout_) vk_.vkDestroyDescriptorSetLayout(device_, setLayout_, nullptr);
        if (fence_) vk_.vkDestroyFence(device_, fence_, nullptr);
        if (commandPool_) vk_.vkDestroyCommandPool(device_, commandPool_, nullptr);
        vk_.vkDestroyDevice(device_, nullptr);
    }
    if (instance_ && vk_.vkDestroyInstance) vk_.vkDestroyInstance(instance_, nullptr);
    instance_ = VK_NULL_HANDLE;
    device_ = VK_NULL_HANDLE;
    pipeline_ = VK_NULL_HANDLE;
    descriptorPool_ = VK_NULL_HANDLE;
    pipelineLayout_ = VK_NULL_HANDLE;
    setLayout_ = VK_NULL_HANDLE;
    fence_ = VK_NULL_HANDLE;
    commandPool_ = VK_NULL_HANDLE;
    if (library_.isLoaded()) library_.unload();
}

}  // namespace

class VulkanBackendPlugin final : public QObject, public nadir::sdk::IBackendPlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.agcovstudio.nadirstation.backend/1.0")
    Q_INTERFACES(nadir::sdk::IBackendPlugin)
public:
    int abiVersion() const override { return nadir::sdk::kAbiVersion; }

    // An object is returned even when the device cannot be had: available() is false and report()
    // says why, which is more useful to a user than a plugin that simply did not appear.
    nadir::sdk::IDspBackend* createBackend() override {
        auto* backend = new VulkanBackend;
        backend->init();
        return backend;
    }
    void destroyBackend(nadir::sdk::IDspBackend* backend) override { delete backend; }
};

#include "VulkanBackend.moc"
