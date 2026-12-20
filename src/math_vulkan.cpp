// Conforma - the engine's Vulkan GPU: a level of the chain `gpu` (conforma/math.h). Built
// with -DCONFORMA_GPU=ON (CMakeLists.txt): the compute shader, src/math_gpu.comp, is compiled
// to SPIR-V then and kept in the engine, so it is only loaded and run.
//
// Vulkan is opened at run time (dlopen of libvulkan.so.1): a binary built with it runs where
// there is no Vulkan, and the chain then goes on to the GPU simulated on the CPU.
//
// The order of a sum is math.h's: the shader adds one lane of one block per invocation, in
// order from +0.0, and join_lanes (src/math_gpu.cpp) joins the eight lanes of each block, and
// the blocks; each operation on an item is rounded on its own in the shader (`precise`). So
// the digits are the CPU's on a device that rounds 64-bit +, -, * and / correctly, as IEEE 754
// says (the tests compare them bit for bit on the device they run on).
//
// No lock. The device, the pipeline and the layouts are made once, by the one thread math.cpp
// lets start Vulkan; each call makes its own buffers, descriptor set, command pool and fence,
// so calls run side by side. A Vulkan queue takes one submission at a time: a call takes it by
// compare-exchange (SpinWord) for the length of vkQueueSubmit only, then spins on its fence
// (vkGetFenceStatus), never waiting in the kernel.
#include <string>

#include "math_levels.hpp"

#ifndef CONFORMA_GPU

// A build without CONFORMA_GPU (the default; the plain g++ command of the README and the
// WebAssembly library compile this file too) has no Vulkan GPU: the chain `gpu` goes on to the
// GPU simulated on the CPU, or starts at a device of the host.
namespace conforma::math {
bool vulkan_start(std::string* why) {
  if (why != nullptr) *why = "this build has no Vulkan GPU (it is built with -DCONFORMA_GPU=ON)";
  return false;
}
std::string vulkan_device() { return {}; }  // GCOVR_EXCL_LINE: called once vulkan_start succeeds, which it never does here
bool vulkan_run(const conforma_math_kernel&, double*) { return false; }  // GCOVR_EXCL_LINE: called once vulkan_start succeeds, which it never does here
}  // namespace conforma::math

#else

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <dlfcn.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "conforma/common.hpp"
#include "math_gpu_spirv.h"  // conforma_gpu_spirv: the SPIR-V of src/math_gpu.comp

namespace conforma::math {

namespace {

#define CONFORMA_VK_INSTANCE_FUNCTIONS(X)     \
  X(vkEnumeratePhysicalDevices)               \
  X(vkGetPhysicalDeviceProperties)            \
  X(vkGetPhysicalDeviceFeatures)              \
  X(vkGetPhysicalDeviceQueueFamilyProperties) \
  X(vkGetPhysicalDeviceMemoryProperties)      \
  X(vkCreateDevice)                           \
  X(vkGetDeviceProcAddr)

#define CONFORMA_VK_DEVICE_FUNCTIONS(X) \
  X(vkGetDeviceQueue)                   \
  X(vkCreateShaderModule)               \
  X(vkDestroyShaderModule)              \
  X(vkCreateDescriptorSetLayout)        \
  X(vkCreatePipelineLayout)             \
  X(vkCreateComputePipelines)           \
  X(vkCreateBuffer)                     \
  X(vkDestroyBuffer)                    \
  X(vkGetBufferMemoryRequirements)      \
  X(vkAllocateMemory)                   \
  X(vkFreeMemory)                       \
  X(vkBindBufferMemory)                 \
  X(vkMapMemory)                        \
  X(vkUnmapMemory)                      \
  X(vkCreateDescriptorPool)             \
  X(vkDestroyDescriptorPool)            \
  X(vkAllocateDescriptorSets)           \
  X(vkUpdateDescriptorSets)             \
  X(vkCreateCommandPool)                \
  X(vkDestroyCommandPool)               \
  X(vkAllocateCommandBuffers)           \
  X(vkBeginCommandBuffer)               \
  X(vkEndCommandBuffer)                 \
  X(vkCmdBindPipeline)                  \
  X(vkCmdBindDescriptorSets)            \
  X(vkCmdPushConstants)                 \
  X(vkCmdDispatch)                      \
  X(vkCmdPipelineBarrier)               \
  X(vkCreateFence)                      \
  X(vkDestroyFence)                     \
  X(vkGetFenceStatus)                   \
  X(vkQueueSubmit)

#define CONFORMA_VK_DECLARE(name) PFN_##name name = nullptr;

/// The push constants of the shader.
struct Push {
  std::uint32_t shape;
  std::uint32_t code_size;
  std::uint32_t n;
  std::uint32_t cols;
  std::uint32_t blocks;
  std::uint32_t first;
  std::uint32_t count;
};

constexpr std::uint32_t kLocal = 64;  // local_size_x of the shader
constexpr std::uint32_t kBindings = 5;

/// The device and what every call shares: made once, never changed after, never freed.
struct Gpu {
  PFN_vkGetInstanceProcAddr get_instance_proc = nullptr;
  CONFORMA_VK_INSTANCE_FUNCTIONS(CONFORMA_VK_DECLARE)
  CONFORMA_VK_DEVICE_FUNCTIONS(CONFORMA_VK_DECLARE)
  VkInstance instance = VK_NULL_HANDLE;
  VkPhysicalDevice physical = VK_NULL_HANDLE;
  VkDevice device = VK_NULL_HANDLE;
  VkQueue queue = VK_NULL_HANDLE;
  std::uint32_t family = 0;
  std::uint32_t memory_type = 0;
  VkDeviceSize max_range = 0;
  std::uint32_t max_groups = 0;
  VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
  VkPipelineLayout pipeline_layout = VK_NULL_HANDLE;
  VkPipeline pipeline = VK_NULL_HANDLE;
  std::string name;
  SpinWord queue_word;
};

Gpu gpu;
bool ready = false;  // written once, by vulkan_start, before math.cpp lets any call see the level

int rank_of(VkPhysicalDeviceType type) {
  switch (type) {
    // GCOVR_EXCL_START: a device of real hardware; docker has only lavapipe, a CPU device
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return 0;
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return 1;
    case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return 2;
    // GCOVR_EXCL_STOP
    case VK_PHYSICAL_DEVICE_TYPE_CPU: return 3;
    default: return 4;  // GCOVR_EXCL_LINE: a device of no known type, only on real hardware
  }
}

const char* kind_of(VkPhysicalDeviceType type) {
  switch (type) {
    // GCOVR_EXCL_START: a device of real hardware; docker has only lavapipe, a CPU device
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return "discrete GPU";
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return "integrated GPU";
    case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return "virtual GPU";
    // GCOVR_EXCL_STOP
    case VK_PHYSICAL_DEVICE_TYPE_CPU: return "a software Vulkan device on the CPU";
    default: return "a Vulkan device";  // GCOVR_EXCL_LINE: a device of no known type, only on real hardware
  }
}

// GCOVR_EXCL_START: reached only when Vulkan or its device refuses (lavapipe in docker does not)
bool fail(std::string* why, const std::string& text) {
  if (why != nullptr) *why = text;
  return false;
}
// GCOVR_EXCL_STOP

bool open_vulkan(std::string* why) {
  void* library = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
  if (library == nullptr) return fail(why, "there is no Vulkan on this machine (libvulkan.so.1 was not found)");
  gpu.get_instance_proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(library, "vkGetInstanceProcAddr"));
  if (gpu.get_instance_proc == nullptr) return fail(why, "libvulkan.so.1 has no vkGetInstanceProcAddr");
  const auto create_instance = reinterpret_cast<PFN_vkCreateInstance>(gpu.get_instance_proc(VK_NULL_HANDLE, "vkCreateInstance"));
  if (create_instance == nullptr) return fail(why, "Vulkan has no vkCreateInstance");
  VkApplicationInfo app{};
  app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
  app.pApplicationName = "conforma";
  app.pEngineName = "conforma";
  app.apiVersion = VK_API_VERSION_1_0;
  VkInstanceCreateInfo instance_info{};
  instance_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
  instance_info.pApplicationInfo = &app;
  if (create_instance(&instance_info, nullptr, &gpu.instance) != VK_SUCCESS) return fail(why, "no Vulkan instance could be made");
#define CONFORMA_VK_LOAD_INSTANCE(name)                                                 \
  gpu.name = reinterpret_cast<PFN_##name>(gpu.get_instance_proc(gpu.instance, #name)); \
  if (gpu.name == nullptr) return fail(why, "Vulkan has no " #name);
  CONFORMA_VK_INSTANCE_FUNCTIONS(CONFORMA_VK_LOAD_INSTANCE)

  std::uint32_t count = 0;
  gpu.vkEnumeratePhysicalDevices(gpu.instance, &count, nullptr);
  std::vector<VkPhysicalDevice> devices(count);
  if (count != 0) gpu.vkEnumeratePhysicalDevices(gpu.instance, &count, devices.data());
  int best = 99;
  for (VkPhysicalDevice d : devices) {
    VkPhysicalDeviceFeatures features{};
    gpu.vkGetPhysicalDeviceFeatures(d, &features);
    if (features.shaderFloat64 != VK_TRUE) continue;
    std::uint32_t families = 0;
    gpu.vkGetPhysicalDeviceQueueFamilyProperties(d, &families, nullptr);
    std::vector<VkQueueFamilyProperties> props(families);
    gpu.vkGetPhysicalDeviceQueueFamilyProperties(d, &families, props.data());
    VkPhysicalDeviceProperties p{};
    gpu.vkGetPhysicalDeviceProperties(d, &p);
    for (std::uint32_t f = 0; f < families; ++f) {
      if ((props[f].queueFlags & VK_QUEUE_COMPUTE_BIT) == 0 || props[f].queueCount == 0) continue;
      if (rank_of(p.deviceType) < best) {
        best = rank_of(p.deviceType);
        gpu.physical = d;
        gpu.family = f;
      }
      break;
    }
  }
  if (gpu.physical == VK_NULL_HANDLE) {
    return fail(why, count == 0 ? "Vulkan finds no device" : "no Vulkan device does 64-bit floats in its shaders");  // GCOVR_EXCL_LINE: no device (docker has lavapipe)
  }
  VkPhysicalDeviceProperties props{};
  gpu.vkGetPhysicalDeviceProperties(gpu.physical, &props);
  gpu.name = std::string(props.deviceName) + ", " + kind_of(props.deviceType);
  gpu.max_range = props.limits.maxStorageBufferRange;
  gpu.max_groups = props.limits.maxComputeWorkGroupCount[0];
  VkPhysicalDeviceMemoryProperties memory{};
  gpu.vkGetPhysicalDeviceMemoryProperties(gpu.physical, &memory);
  const VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
  bool found = false;
  for (std::uint32_t t = 0; t < memory.memoryTypeCount && !found; ++t) {
    if ((memory.memoryTypes[t].propertyFlags & wanted) == wanted) {
      gpu.memory_type = t;
      found = true;
    }
  }
  if (!found) return fail(why, "the Vulkan device has no memory the CPU can write and read");

  const float priority = 1.0f;
  VkDeviceQueueCreateInfo queue_info{};
  queue_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
  queue_info.queueFamilyIndex = gpu.family;
  queue_info.queueCount = 1;
  queue_info.pQueuePriorities = &priority;
  VkPhysicalDeviceFeatures enabled{};
  enabled.shaderFloat64 = VK_TRUE;
  VkDeviceCreateInfo device_info{};
  device_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
  device_info.queueCreateInfoCount = 1;
  device_info.pQueueCreateInfos = &queue_info;
  device_info.pEnabledFeatures = &enabled;
  if (gpu.vkCreateDevice(gpu.physical, &device_info, nullptr, &gpu.device) != VK_SUCCESS) {
    return fail(why, "the Vulkan device could not be opened");  // GCOVR_EXCL_LINE: the driver refuses (lavapipe does not)
  }
#define CONFORMA_VK_LOAD_DEVICE(name)                                                   \
  gpu.name = reinterpret_cast<PFN_##name>(gpu.vkGetDeviceProcAddr(gpu.device, #name)); \
  if (gpu.name == nullptr) return fail(why, "Vulkan has no " #name);
  CONFORMA_VK_DEVICE_FUNCTIONS(CONFORMA_VK_LOAD_DEVICE)
  gpu.vkGetDeviceQueue(gpu.device, gpu.family, 0, &gpu.queue);

  VkShaderModuleCreateInfo module_info{};
  module_info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
  module_info.codeSize = sizeof conforma_gpu_spirv;
  module_info.pCode = conforma_gpu_spirv;
  VkShaderModule module = VK_NULL_HANDLE;
  if (gpu.vkCreateShaderModule(gpu.device, &module_info, nullptr, &module) != VK_SUCCESS) {
    return fail(why, "the Vulkan device refused the shader");  // GCOVR_EXCL_LINE: the driver refuses (lavapipe does not)
  }
  VkDescriptorSetLayoutBinding bindings[kBindings]{};
  for (std::uint32_t b = 0; b < kBindings; ++b) {
    bindings[b].binding = b;
    bindings[b].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[b].descriptorCount = 1;
    bindings[b].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
  }
  VkDescriptorSetLayoutCreateInfo set_info{};
  set_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
  set_info.bindingCount = kBindings;
  set_info.pBindings = bindings;
  bool made = gpu.vkCreateDescriptorSetLayout(gpu.device, &set_info, nullptr, &gpu.set_layout) == VK_SUCCESS;
  const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push)};
  VkPipelineLayoutCreateInfo layout_info{};
  layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
  layout_info.setLayoutCount = 1;
  layout_info.pSetLayouts = &gpu.set_layout;
  layout_info.pushConstantRangeCount = 1;
  layout_info.pPushConstantRanges = &range;
  made = made && gpu.vkCreatePipelineLayout(gpu.device, &layout_info, nullptr, &gpu.pipeline_layout) == VK_SUCCESS;
  VkComputePipelineCreateInfo pipeline_info{};
  pipeline_info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
  pipeline_info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  pipeline_info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
  pipeline_info.stage.module = module;
  pipeline_info.stage.pName = "main";
  pipeline_info.layout = gpu.pipeline_layout;
  made = made && gpu.vkCreateComputePipelines(gpu.device, VK_NULL_HANDLE, 1, &pipeline_info, nullptr, &gpu.pipeline) == VK_SUCCESS;
  gpu.vkDestroyShaderModule(gpu.device, module, nullptr);
  if (!made) return fail(why, "the compute pipeline could not be made on the Vulkan device");
  return true;
}

/// One buffer of a call, in memory the CPU writes and reads.
struct Buffer {
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  void* mapped = nullptr;
};

/// What one call makes, freed when the call ends.
class Call {
 public:
  Call() = default;
  Call(const Call&) = delete;
  Call& operator=(const Call&) = delete;
  ~Call() {
    if (fence_ != VK_NULL_HANDLE) gpu.vkDestroyFence(gpu.device, fence_, nullptr);
    if (pool_ != VK_NULL_HANDLE) gpu.vkDestroyCommandPool(gpu.device, pool_, nullptr);
    if (descriptors_ != VK_NULL_HANDLE) gpu.vkDestroyDescriptorPool(gpu.device, descriptors_, nullptr);
    for (Buffer& b : buffers_) {
      if (b.mapped != nullptr) gpu.vkUnmapMemory(gpu.device, b.memory);
      if (b.buffer != VK_NULL_HANDLE) gpu.vkDestroyBuffer(gpu.device, b.buffer, nullptr);
      if (b.memory != VK_NULL_HANDLE) gpu.vkFreeMemory(gpu.device, b.memory, nullptr);
    }
  }

  /// A buffer of `bytes` (at least 8), mapped; null when it cannot be made.
  void* add(std::size_t bytes) {
    buffers_.emplace_back();
    Buffer& b = buffers_.back();
    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = std::max<std::size_t>(bytes, 8);
    info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (gpu.vkCreateBuffer(gpu.device, &info, nullptr, &b.buffer) != VK_SUCCESS) return nullptr;
    VkMemoryRequirements needs{};
    gpu.vkGetBufferMemoryRequirements(gpu.device, b.buffer, &needs);
    if ((needs.memoryTypeBits & (1u << gpu.memory_type)) == 0) return nullptr;
    VkMemoryAllocateInfo alloc{};
    alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    alloc.allocationSize = needs.size;
    alloc.memoryTypeIndex = gpu.memory_type;
    if (gpu.vkAllocateMemory(gpu.device, &alloc, nullptr, &b.memory) != VK_SUCCESS) return nullptr;
    if (gpu.vkBindBufferMemory(gpu.device, b.buffer, b.memory, 0) != VK_SUCCESS) return nullptr;
    if (gpu.vkMapMemory(gpu.device, b.memory, 0, VK_WHOLE_SIZE, 0, &b.mapped) != VK_SUCCESS) {
      b.mapped = nullptr;  // GCOVR_EXCL_LINE: the driver refuses to map (lavapipe does not)
      return nullptr;      // GCOVR_EXCL_LINE
    }
    return b.mapped;
  }

  /// Binds the buffers, records the dispatches, runs them; true once the device is done.
  bool run(Push push, std::uint32_t work) {
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kBindings};
    VkDescriptorPoolCreateInfo pool_info{};
    pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pool_info.maxSets = 1;
    pool_info.poolSizeCount = 1;
    pool_info.pPoolSizes = &size;
    if (gpu.vkCreateDescriptorPool(gpu.device, &pool_info, nullptr, &descriptors_) != VK_SUCCESS) return false;
    VkDescriptorSetAllocateInfo set_alloc{};
    set_alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    set_alloc.descriptorPool = descriptors_;
    set_alloc.descriptorSetCount = 1;
    set_alloc.pSetLayouts = &gpu.set_layout;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (gpu.vkAllocateDescriptorSets(gpu.device, &set_alloc, &set) != VK_SUCCESS) return false;
    VkDescriptorBufferInfo infos[kBindings]{};
    VkWriteDescriptorSet writes[kBindings]{};
    for (std::uint32_t b = 0; b < kBindings; ++b) {
      infos[b] = VkDescriptorBufferInfo{buffers_[b].buffer, 0, VK_WHOLE_SIZE};
      writes[b].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[b].dstSet = set;
      writes[b].dstBinding = b;
      writes[b].descriptorCount = 1;
      writes[b].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      writes[b].pBufferInfo = &infos[b];
    }
    gpu.vkUpdateDescriptorSets(gpu.device, kBindings, writes, 0, nullptr);

    VkCommandPoolCreateInfo command_info{};
    command_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    command_info.queueFamilyIndex = gpu.family;
    if (gpu.vkCreateCommandPool(gpu.device, &command_info, nullptr, &pool_) != VK_SUCCESS) return false;
    VkCommandBufferAllocateInfo command_alloc{};
    command_alloc.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    command_alloc.commandPool = pool_;
    command_alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    command_alloc.commandBufferCount = 1;
    VkCommandBuffer commands = VK_NULL_HANDLE;
    if (gpu.vkAllocateCommandBuffers(gpu.device, &command_alloc, &commands) != VK_SUCCESS) return false;
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (gpu.vkBeginCommandBuffer(commands, &begin) != VK_SUCCESS) return false;
    gpu.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, gpu.pipeline);
    gpu.vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, gpu.pipeline_layout, 0, 1, &set, 0, nullptr);
    // Each dispatch writes its own range of the results: no barrier between them.
    const std::uint64_t per_dispatch = std::uint64_t{gpu.max_groups} * kLocal;
    for (std::uint64_t first = 0; first < work; first += per_dispatch) {
      push.first = static_cast<std::uint32_t>(first);
      const std::uint64_t items = std::min<std::uint64_t>(per_dispatch, work - first);
      gpu.vkCmdPushConstants(commands, gpu.pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, &push);
      gpu.vkCmdDispatch(commands, static_cast<std::uint32_t>((items + kLocal - 1) / kLocal), 1, 1);
    }
    VkMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    gpu.vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, nullptr, 0,
                             nullptr);
    if (gpu.vkEndCommandBuffer(commands) != VK_SUCCESS) return false;

    VkFenceCreateInfo fence_info{};
    fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    if (gpu.vkCreateFence(gpu.device, &fence_info, nullptr, &fence_) != VK_SUCCESS) return false;
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &commands;
    VkResult submitted = VK_SUCCESS;
    {
      const SpinHold hold(gpu.queue_word);
      submitted = gpu.vkQueueSubmit(gpu.queue, 1, &submit, fence_);
    }
    if (submitted != VK_SUCCESS) return false;
    // Spin on the fence: the device works; this thread pauses, then gives its time away.
    Backoff backoff;
    for (;;) {
      const VkResult status = gpu.vkGetFenceStatus(gpu.device, fence_);
      if (status == VK_SUCCESS) return true;
      if (status != VK_NOT_READY) {
        // A lost device: the fence will not signal. What the call made is left to the process
        // rather than freed under work that may still run.
        // GCOVR_EXCL_START: a lost device, only on real hardware
        fence_ = VK_NULL_HANDLE;
        pool_ = VK_NULL_HANDLE;
        descriptors_ = VK_NULL_HANDLE;
        buffers_.clear();
        return false;
        // GCOVR_EXCL_STOP
      }
      backoff.pause();
    }
  }

 private:
  std::vector<Buffer> buffers_;
  VkDescriptorPool descriptors_ = VK_NULL_HANDLE;
  VkCommandPool pool_ = VK_NULL_HANDLE;
  VkFence fence_ = VK_NULL_HANDLE;
};

}  // namespace

bool vulkan_start(std::string* why) {
  ready = open_vulkan(why);
  return ready;
}

std::string vulkan_device() { return ready ? gpu.name : std::string(); }

bool vulkan_run(const conforma_math_kernel& k, double* out) {
  if (!ready) return false;
  // An accurate sum is handed back: Vulkan does not promise a correctly rounded double fma.
  if (accurate(k.shape)) return false;
  const bool map = k.shape == CONFORMA_MATH_MAP;
  const std::uint64_t results = map ? k.n : std::uint64_t{k.rows} * k.cols;
  if (results == 0) return true;
  const std::uint64_t blocks = std::max<std::uint64_t>(blocks_of(k.n), 1);
  const std::uint64_t work = gpu_work(k);
  // Indices are 32-bit in the shader.
  if (k.n >= (std::uint64_t{1} << 31) || work >= (std::uint64_t{1} << 32)) return false;
  // The shader runs NEG and ABS, exact in any double. SQRT, EXP, ACOS and ASIN are handed back:
  // a GPU's doubles do not promise the CPU's digits for them (Vulkan has no double exp, acos
  // or asin, and its double sqrt is not correctly rounded).
  for (std::size_t p = 0; p < k.code_size; ++p) {
    const std::uint8_t op = k.code[p];
    if (op == CONFORMA_MATH_INPUT || op == CONFORMA_MATH_SCALAR) {
      ++p;
    } else if (op >= CONFORMA_MATH_SQRT && op <= CONFORMA_MATH_ASIN) {
      return false;
    }
  }

  // The items of every input one after the other; meta says where each starts.
  std::vector<std::uint32_t> meta(2 * k.n_inputs, 0);
  std::vector<std::uint32_t> tables;
  std::uint64_t at = 0;
  for (std::size_t j = 0; j < k.n_inputs; ++j) {
    const conforma_math_input& in = k.inputs[j];
    meta[2 * j] = in.axis;
    if (in.axis == CONFORMA_MATH_VECTOR) {
      meta[2 * j + 1] = static_cast<std::uint32_t>(at);
      at += k.n;
    } else {
      const std::size_t rows = in.axis == CONFORMA_MATH_BY_ROW ? k.rows : k.cols;
      meta[2 * j + 1] = static_cast<std::uint32_t>(2 * k.n_inputs + tables.size());
      for (std::size_t r = 0; r < rows; ++r) {
        tables.push_back(static_cast<std::uint32_t>(at));
        at += k.n;
      }
    }
  }
  meta.insert(meta.end(), tables.begin(), tables.end());
  const std::uint64_t data_bytes = at * sizeof(double);
  const std::uint64_t out_bytes = work * sizeof(double);
  if (at >= (std::uint64_t{1} << 32) || data_bytes > gpu.max_range || out_bytes > gpu.max_range) return false;

  const std::vector<std::uint32_t> code(k.code, k.code + k.code_size);
  Call call;
  void* code_at = call.add(code.size() * sizeof(std::uint32_t));
  void* data_at = code_at != nullptr ? call.add(static_cast<std::size_t>(data_bytes)) : nullptr;
  void* meta_at = data_at != nullptr ? call.add(meta.size() * sizeof(std::uint32_t)) : nullptr;
  void* scalars_at = meta_at != nullptr ? call.add(k.n_scalars * sizeof(double)) : nullptr;
  void* out_at = scalars_at != nullptr ? call.add(static_cast<std::size_t>(out_bytes)) : nullptr;
  if (out_at == nullptr) return false;
  std::memcpy(code_at, code.data(), code.size() * sizeof(std::uint32_t));
  auto* data = static_cast<double*>(data_at);
  for (std::size_t j = 0; j < k.n_inputs && k.n != 0; ++j) {
    const conforma_math_input& in = k.inputs[j];
    if (in.axis == CONFORMA_MATH_VECTOR) {
      std::memcpy(data + meta[2 * j + 1], in.data, k.n * sizeof(double));
    } else {
      const std::size_t rows = in.axis == CONFORMA_MATH_BY_ROW ? k.rows : k.cols;
      for (std::size_t r = 0; r < rows; ++r) std::memcpy(data + meta[meta[2 * j + 1] + r], in.rows[r], k.n * sizeof(double));
    }
  }
  std::memcpy(meta_at, meta.data(), meta.size() * sizeof(std::uint32_t));
  if (k.n_scalars != 0) std::memcpy(scalars_at, k.scalars, k.n_scalars * sizeof(double));

  const Push push{map ? 0u : 1u,
                  static_cast<std::uint32_t>(code.size()),
                  static_cast<std::uint32_t>(k.n),
                  static_cast<std::uint32_t>(map ? 1 : k.cols),
                  static_cast<std::uint32_t>(blocks),
                  0,
                  static_cast<std::uint32_t>(work)};
  if (!call.run(push, static_cast<std::uint32_t>(work))) return false;
  const auto* got = static_cast<const double*>(out_at);
  if (map) {
    std::memcpy(out, got, k.n * sizeof(double));
  } else {
    join_lanes(got, static_cast<std::size_t>(results), static_cast<std::size_t>(blocks), k.shape == CONFORMA_MATH_SUM_SQRT, out);
  }
  return true;
}

}  // namespace conforma::math

#endif  // CONFORMA_GPU
