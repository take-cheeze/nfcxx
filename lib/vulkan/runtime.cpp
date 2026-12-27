// The CUDA runtime API of lib/vulkan/cuda_runtime.h on Vulkan 1.3 (docs/notes/cuda-vulkan.md).
//
// One device, one queue, one order. A call records commands; they are submitted when enough are waiting, when the queue is idle,
// and when the host waits. A timeline semaphore counts the submissions. Every command but the nodes of a graph that do not depend
// on each other waits for the ones before it.
//
// Environment:
//   NFCXX_VK_DEVICE=N or NAME   the device by its index or a part of its name (default: the first one that can run the kernels)
//   NFCXX_VK_PROFILE=1          the time of each kernel on the device, printed at the end
//   NFCXX_VK_VALIDATE=1         the validation layer
//   NFCXX_VK_DOT2=0             no VK_VALVE_shader_mixed_float_dot_product
#include <dlfcn.h>
#include <vulkan/vulkan.h>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "cuda_runtime.h"

namespace {

using Lock = std::lock_guard<std::recursive_mutex>;
std::recursive_mutex g_lock;
cudaError_t g_last = cudaSuccess;
__attribute__((noinline)) cudaError_t fail(cudaError_t e) {
  if (e != cudaSuccess && e != cudaErrorNotReady) {
    g_last = e;
    static const bool tell = std::getenv("NFCXX_VK_TRACE") != nullptr;
    if (tell) {   // the call that failed, by its place (addr2line)
      Dl_info i{};
      const char *at = static_cast<const char *>(__builtin_return_address(0));
      dladdr(at, &i);
      std::fprintf(stderr, "nfcxx vulkan: error %d from %s+0x%zx\n", static_cast<int>(e), i.dli_fname ? i.dli_fname : "?", static_cast<size_t>(at - static_cast<const char *>(i.dli_fbase)));
    }
  }
  return e;
}

struct Buf {
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  uint64_t address = 0;
  size_t size = 0;
  char *host = nullptr;
};

constexpr size_t kRing = 64u << 20;     // staging memory of the copies and of long argument lists
constexpr uint32_t kStamps = 8192;

}  // namespace

struct nfcxx_vk_library {
  Buf globals;
  std::map<std::string, std::pair<uint64_t, uint64_t>> vars;
  std::map<std::string, std::unique_ptr<nfcxx_vk_kernel>> kernels;
};
struct nfcxx_vk_kernel {
  nfcxx_vk_library *lib = nullptr;
  std::string name;
  VkShaderModule module = VK_NULL_HANDLE;
  uint32_t args = 0, shared = 0, flags = 0;            // flags: 1 uses the warp, 2 dynamic shared memory, 4 arguments in a buffer
  std::vector<std::pair<uint32_t, uint32_t>> params;   // offset, size
  std::map<std::vector<uint32_t>, VkPipeline> pipelines;
  double ms = 0;
  uint64_t runs = 0;
  bool subgroups = false;   // it has warp operations
};
struct nfcxx_vk_stream { int unused; };
struct nfcxx_vk_event { uint64_t value = 0; int stamp = -1; std::chrono::steady_clock::time_point host; };

namespace {

struct Launch {
  nfcxx_vk_kernel *kernel = nullptr;
  dim3 grid, block;
  uint32_t smem = 0;
  std::vector<char> args;
};

void at_exit();

struct Ctx {
  VkInstance instance = VK_NULL_HANDLE;
  VkPhysicalDevice phys = VK_NULL_HANDLE;
  VkDevice dev = VK_NULL_HANDLE;
  VkQueue queue = VK_NULL_HANDLE;
  VkPhysicalDeviceProperties props{};
  VkPhysicalDeviceMemoryProperties mem{};
  uint32_t family = 0, max_shared = 0, max_groups = 0;
  VkCommandPool pool = VK_NULL_HANDLE;
  VkSemaphore timeline = VK_NULL_HANDLE;
  VkPipelineLayout layout = VK_NULL_HANDLE;
  VkPipelineCache cache = VK_NULL_HANDLE;
  VkQueryPool stamps = VK_NULL_HANDLE;
  uint32_t next_stamp = 0;
  std::vector<std::pair<uint32_t, nfcxx_vk_kernel *>> timed;
  bool profile = false, lost = false;
  bool trace = false;
  // NFCXX_VK_TRACE=2: each launch leaves its number in host memory when it is done, and a thread tells of one that is not
  bool watch = false;
  double compile_ms = 0;   // of the driver, for the pipelines
  Buf mark;
  uint32_t marks = 0;
  std::map<uint32_t, std::string> marked;
  std::mutex mark_lock;
  VkCommandBuffer cmd = VK_NULL_HANDLE;   // the one being recorded, for the submission `submitted + 1`
  uint32_t waiting = 0;
  std::condition_variable_any recording;  // `cmd` has work that is not submitted
  bool stop = false;                      // the program ends
  bool has_warps = true;                   // subgroups of 32; false only with NFCXX_VK_ANY_SUBGROUP
  uint64_t submitted = 0;
  std::deque<std::pair<uint64_t, VkCommandBuffer>> flying;
  std::deque<std::pair<uint64_t, Buf>> dying;
  std::vector<VkCommandBuffer> idle;
  Buf ring;
  size_t ring_at = 0;
  std::map<uint64_t, Buf> buffers;        // by address
  std::map<char *, uint64_t> pinned;      // host memory of cudaHostAlloc to its address

  bool ok(VkResult r, const char *what) {
    if (r == VK_SUCCESS) return true;
    if (lost) return false;   // told once
    std::fprintf(stderr, "nfcxx vulkan: %s: VkResult %d\n", what, static_cast<int>(r));
    if (r == VK_ERROR_DEVICE_LOST) lost = true;
    return false;
  }

  // What GLSL cannot say. A GLSL fma may be a product and a sum, and Mesa makes it that; OpFmaKHR (VK_KHR_shader_fma) may not. A
  // conversion to a half and back may be left out unless the conversion is decorated as an exact operation. The tensor cores' product
  // is written with the dot product of VK_VALVE_shader_mixed_float_dot_product (AMD's v_dot2_f32_f16), and without it in floats.
  static std::vector<uint32_t> exact(const std::vector<uint32_t> &w, bool fma, bool dot2) {
    std::vector<uint32_t> o(w.begin(), w.begin() + 5), halves;
    uint32_t half = 0;
    std::set<uint32_t> small;
    uint32_t bound = w[3], single = 0, pair = 0;   // the types float and vec2
    for (size_t i = 5; i < w.size(); i += std::max(1u, w[i] >> 16)) {
      const uint32_t op = w[i] & 0xffff;
      if (op == 22 && w[i + 2] == 16) half = w[i + 1], small.insert(half);
      if (op == 23 && small.count(w[i + 2])) small.insert(w[i + 1]);
      if (op == 22 && w[i + 2] == 32) single = w[i + 1];
      if (op == 23 && w[i + 2] == single && w[i + 3] == 2) pair = w[i + 1];
      if (op == 115 && small.count(w[i + 1])) halves.push_back(w[i + 2]);
    }
    int at = 0;
    for (size_t i = 5; i < w.size();) {
      const uint32_t op = w[i] & 0xffff, n = std::max(1u, w[i] >> 16);
      if (at == 0 && op != 17) {
        at = 1;
        const char name[12] = "SPV_KHR_fma";
        uint32_t s[3];
        std::memcpy(s, name, 12);
        if (fma) o.insert(o.end(), {2u << 16 | 17, 6030, 4u << 16 | 10, s[0], s[1], s[2]});
      }
      if (at == 1 && op >= 19 && op <= 39) {
        at = 2;
        for (uint32_t id : halves) o.insert(o.end(), {3u << 16 | 71, id, 42});   // NoContraction
      }
      if (fma && op == 12 && n == 8 && w[i + 4] == 50) o.insert(o.end(), {6u << 16 | 4427, w[i + 1], w[i + 2], w[i + 5], w[i + 6], w[i + 7]});
      else if (!dot2 && !pair && op == 22 && w[i + 2] == 32) o.insert(o.end(), {w[i], w[i + 1], w[i + 2], 4u << 16 | 23, pair = bound++, single, 2});
      else if (!dot2 && op == 17 && w[i + 1] == 6912) {}   // (the extension's capability and name)
      else if (!dot2 && op == 10 && std::strcmp(reinterpret_cast<const char *>(&w[i + 1]), "SPV_VALVE_mixed_float_dot_product") == 0) {}
      else if (!dot2 && op == 6916) {   // OpFDot2MixAcc32VALVE type, id, a, b, c: the halves as floats, their dot product, plus c
        const uint32_t a = bound++, b = bound++, d = bound++;
        o.insert(o.end(), {4u << 16 | 115, pair, a, w[i + 3], 4u << 16 | 115, pair, b, w[i + 4], 5u << 16 | 148, w[i + 1], d, a, b,
                           5u << 16 | 129, w[i + 1], w[i + 2], d, w[i + 5]});
      }
      else o.insert(o.end(), w.begin() + static_cast<long>(i), w.begin() + static_cast<long>(i + n));
      i += n;
    }
    o[3] = bound;
    return o;
  }

  // the features the shaders use
  struct Features {
    VkPhysicalDeviceFeatures2 f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    VkPhysicalDeviceVulkan11Features v11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    VkPhysicalDeviceVulkan12Features v12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceVulkan13Features v13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceShaderAtomicFloatFeaturesEXT af{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_FEATURES_EXT};
    VkPhysicalDeviceWorkgroupMemoryExplicitLayoutFeaturesKHR wm{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_WORKGROUP_MEMORY_EXPLICIT_LAYOUT_FEATURES_KHR};
    VkPhysicalDeviceShaderMaximalReconvergenceFeaturesKHR mr{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_MAXIMAL_RECONVERGENCE_FEATURES_KHR};
    std::vector<VkBool32 *> needed;
    Features() {
      f.pNext = &v11; v11.pNext = &v12; v12.pNext = &v13; v13.pNext = &af; af.pNext = &wm; wm.pNext = &mr;
      needed = {&f.features.shaderInt64, &f.features.shaderInt16, &f.features.shaderFloat64, &v11.storageBuffer16BitAccess,
                &v12.storageBuffer8BitAccess, &v12.shaderInt8, &v12.shaderFloat16, &v12.bufferDeviceAddress, &v12.scalarBlockLayout,
                &v12.timelineSemaphore, &v12.hostQueryReset, &v12.vulkanMemoryModel, &v12.vulkanMemoryModelDeviceScope,
                &v12.shaderSubgroupExtendedTypes, &v12.shaderBufferInt64Atomics, &v13.subgroupSizeControl, &v13.computeFullSubgroups,
                &v13.synchronization2, &v13.maintenance4, &af.shaderBufferFloat32Atomics, &af.shaderBufferFloat32AtomicAdd,
                &af.shaderSharedFloat32Atomics, &af.shaderSharedFloat32AtomicAdd, &wm.workgroupMemoryExplicitLayout,
                &wm.workgroupMemoryExplicitLayoutScalarBlockLayout, &wm.workgroupMemoryExplicitLayout8BitAccess,
                &wm.workgroupMemoryExplicitLayout16BitAccess, &mr.shaderMaximalReconvergence};
    }
  };
  static constexpr const char *kExtensions[] = {"VK_EXT_shader_atomic_float", "VK_KHR_workgroup_memory_explicit_layout",
                                                "VK_KHR_shader_maximal_reconvergence"};
  bool fma = false, dot2 = false;
  static bool has(VkPhysicalDevice p, const char *name) {
    uint32_t n = 0;
    vkEnumerateDeviceExtensionProperties(p, nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> e(n);
    vkEnumerateDeviceExtensionProperties(p, nullptr, &n, e.data());
    return std::any_of(e.begin(), e.end(), [&](const auto &q) { return std::strcmp(q.extensionName, name) == 0; });
  }
  static bool usable(VkPhysicalDevice p) {
    VkPhysicalDeviceProperties pr;
    vkGetPhysicalDeviceProperties(p, &pr);
    if (pr.apiVersion < VK_API_VERSION_1_3) return false;
    for (const char *x : kExtensions) if (!has(p, x)) return false;
    Features f;
    vkGetPhysicalDeviceFeatures2(p, &f.f);
    for (VkBool32 *b : f.needed) if (!*b) return false;
    VkPhysicalDeviceVulkan13Properties v13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES};
    VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &v13, {}};
    vkGetPhysicalDeviceProperties2(p, &p2);
    return (warps(v13) || any_subgroup()) && pr.limits.maxPushConstantsSize >= 256;
  }
  static bool warps(const VkPhysicalDeviceVulkan13Properties &p) {
    return p.minSubgroupSize <= 32 && p.maxSubgroupSize >= 32 && (p.requiredSubgroupSizeStages & VK_SHADER_STAGE_COMPUTE_BIT);
  }
  // NFCXX_VK_ANY_SUBGROUP=1 takes a device without subgroups of 32 too (Mesa's CPU device), for kernels that have no warp operations
  static bool any_subgroup() {
    const char *v = std::getenv("NFCXX_VK_ANY_SUBGROUP");
    return v && *v == '1';
  }
  // Whether a shader has operations of a subgroup, or reads one of its built-in variables
  static bool uses_subgroups(const std::vector<uint32_t> &w) {
    for (size_t i = 5; i < w.size() && (w[i] >> 16); i += w[i] >> 16) {
      const uint32_t op = w[i] & 0xffffu;
      if (op >= 333 && op <= 366) return true;   // OpGroupNonUniformElect to OpGroupNonUniformQuadSwap
      if (op == 71 && (w[i] >> 16) == 4 && w[i + 2] == 11 && ((w[i + 3] >= 36 && w[i + 3] <= 41) || (w[i + 3] >= 4416 && w[i + 3] <= 4420))) return true;
    }
    return false;
  }

  bool init() {
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "nfcxx";
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ic{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ic.pApplicationInfo = &app;
    const char *layer = "VK_LAYER_KHRONOS_validation";
    if (const char *v = std::getenv("NFCXX_VK_VALIDATE"); v && *v == '1') { ic.enabledLayerCount = 1; ic.ppEnabledLayerNames = &layer; }
    if (!ok(vkCreateInstance(&ic, nullptr, &instance), "vkCreateInstance")) return false;
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(instance, &n, nullptr);
    std::vector<VkPhysicalDevice> ds(n);
    vkEnumeratePhysicalDevices(instance, &n, ds.data());
    const char *want = std::getenv("NFCXX_VK_DEVICE");
    const bool index = want && *want && std::strspn(want, "0123456789") == std::strlen(want);
    for (uint32_t i = 0; i < n && !phys; i++) {
      VkPhysicalDeviceProperties p;
      vkGetPhysicalDeviceProperties(ds[i], &p);
      if (want && *want && (index ? static_cast<uint32_t>(std::atoi(want)) != i : std::strstr(p.deviceName, want) == nullptr)) continue;
      if (usable(ds[i])) phys = ds[i];
    }
    if (!phys) {
      std::fprintf(stderr, "nfcxx vulkan: no device has what the kernels need (Vulkan 1.3, subgroups of 32, 64-bit addresses, float atomics)\n");
      return false;
    }
    vkGetPhysicalDeviceProperties(phys, &props);
    VkPhysicalDeviceVulkan13Properties v13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES};
    VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &v13, {}};
    vkGetPhysicalDeviceProperties2(phys, &p2);
    has_warps = warps(v13);
    vkGetPhysicalDeviceMemoryProperties(phys, &mem);
    max_shared = props.limits.maxComputeSharedMemorySize;
    max_groups = props.limits.maxComputeWorkGroupCount[0];
    vkGetPhysicalDeviceQueueFamilyProperties(phys, &n, nullptr);
    std::vector<VkQueueFamilyProperties> q(n);
    vkGetPhysicalDeviceQueueFamilyProperties(phys, &n, q.data());
    family = n;
    for (uint32_t i = 0; i < n; i++)   // one that has compute only, when there is one: nothing of the desktop is on it
      if ((q[i].queueFlags & VK_QUEUE_COMPUTE_BIT) && (family == n || !(q[i].queueFlags & VK_QUEUE_GRAPHICS_BIT))) {
        family = i;
        if (!(q[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) break;
      }
    const float prio = 1.0f;
    VkDeviceQueueCreateInfo qc{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qc.queueFamilyIndex = family;
    qc.queueCount = 1;
    qc.pQueuePriorities = &prio;
    Features f;
    for (VkBool32 *b : f.needed) *b = VK_TRUE;
    VkDeviceCreateInfo dc{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dc.pNext = &f.f;
    dc.queueCreateInfoCount = 1;
    dc.pQueueCreateInfos = &qc;
    std::vector<const char *> ext(std::begin(kExtensions), std::end(kExtensions));
    // (VkPhysicalDeviceShaderMixedFloatDotProductFeaturesVALVE, newer than most headers)
    struct { VkStructureType sType; void *pNext; VkBool32 half, half_to_half, bf16, fp8; } df{static_cast<VkStructureType>(1000673000), nullptr, 0, 0, 0, 0};
    const char *use = std::getenv("NFCXX_VK_DOT2");
    if (has(phys, "VK_VALVE_shader_mixed_float_dot_product") && !(use && *use == '0')) {
      VkPhysicalDeviceFeatures2 q{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &df, {}};
      vkGetPhysicalDeviceFeatures2(phys, &q);
      dot2 = df.half;
      if (dot2) { df = {df.sType, const_cast<void *>(dc.pNext), VK_TRUE, 0, 0, 0}; dc.pNext = &df; ext.push_back("VK_VALVE_shader_mixed_float_dot_product"); }
    }
#ifdef VK_KHR_shader_fma
    VkPhysicalDeviceShaderFmaFeaturesKHR ff{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FMA_FEATURES_KHR};
    if (has(phys, "VK_KHR_shader_fma")) {
      VkPhysicalDeviceFeatures2 q{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &ff, {}};
      vkGetPhysicalDeviceFeatures2(phys, &q);
      fma = ff.shaderFmaFloat16 && ff.shaderFmaFloat32 && ff.shaderFmaFloat64;
      if (fma) { ff.pNext = nullptr; f.mr.pNext = &ff; ext.push_back("VK_KHR_shader_fma"); }
    }
#endif
    dc.enabledExtensionCount = static_cast<uint32_t>(ext.size());
    dc.ppEnabledExtensionNames = ext.data();
    if (!ok(vkCreateDevice(phys, &dc, nullptr, &dev), "vkCreateDevice")) return false;
    vkGetDeviceQueue(dev, family, 0, &queue);
    VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pc.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pc.queueFamilyIndex = family;
    VkSemaphoreTypeCreateInfo st{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    st.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkSemaphoreCreateInfo sc{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &st, 0};
    VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, 256};
    VkPipelineLayoutCreateInfo lc{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    lc.pushConstantRangeCount = 1;
    lc.pPushConstantRanges = &range;
    VkPipelineCacheCreateInfo cc{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    VkQueryPoolCreateInfo qp{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    qp.queryType = VK_QUERY_TYPE_TIMESTAMP;
    qp.queryCount = kStamps;
    if (!ok(vkCreateCommandPool(dev, &pc, nullptr, &pool), "vkCreateCommandPool") || !ok(vkCreateSemaphore(dev, &sc, nullptr, &timeline), "vkCreateSemaphore") ||
        !ok(vkCreatePipelineLayout(dev, &lc, nullptr, &layout), "vkCreatePipelineLayout") || !ok(vkCreatePipelineCache(dev, &cc, nullptr, &cache), "vkCreatePipelineCache") ||
        !ok(vkCreateQueryPool(dev, &qp, nullptr, &stamps), "vkCreateQueryPool"))
      return false;
    vkResetQueryPool(dev, stamps, 0, kStamps);
    const char *pf = std::getenv("NFCXX_VK_PROFILE");
    profile = pf && *pf == '1';
    const char *tr = std::getenv("NFCXX_VK_TRACE");
    trace = tr && *tr == '1';
    watch = tr && *tr == '2';
    if (watch) {
      if (!create(16, true, mark)) return false;
      std::memset(mark.host, 0, 16);
      std::thread([this] { watchdog(); }).detach();
    }
    return create(kRing, true, ring);
  }

  // `cached`: memory the host reads and writes. Else the device's own, which the host can map too where there is such a type.
  bool create(size_t size, bool cached, Buf &b) {
    VkBufferCreateInfo bc{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bc.size = std::max<size_t>(16, (size + 3) / 4 * 4);
    // Mesa's CPU device goes on with a loop's body after the last lane has left, and does not mask a load from an address that all lanes
    // share: `for (i = 0; i < n; i++) s += p[i];` reads p[n]. The page after a buffer may not be there.
    if (!has_warps) bc.size += 4096;
    bc.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (vkCreateBuffer(dev, &bc, nullptr, &b.buffer) != VK_SUCCESS) return false;
    VkMemoryRequirements rq;
    vkGetBufferMemoryRequirements(dev, b.buffer, &rq);
    const VkMemoryPropertyFlags local = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, map = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    const std::vector<VkMemoryPropertyFlags> order = cached ? std::vector<VkMemoryPropertyFlags>{map | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, map} : std::vector<VkMemoryPropertyFlags>{local | map, local};
    const VkMemoryPropertyFlags amd = 0xc0;   // the types of VK_AMD_device_coherent_memory, which need its feature
    for (VkMemoryPropertyFlags want : order)
      for (uint32_t i = 0; i < mem.memoryTypeCount; i++) {
        const VkMemoryPropertyFlags f = mem.memoryTypes[i].propertyFlags;
        if (!(rq.memoryTypeBits >> i & 1) || (f & want) != want || (f & amd)) continue;
        VkMemoryAllocateFlagsInfo fi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
        fi.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &fi, rq.size, i};
        if (vkAllocateMemory(dev, &ai, nullptr, &b.memory) != VK_SUCCESS) continue;
        vkBindBufferMemory(dev, b.buffer, b.memory, 0);
        if (f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) {
          void *p = nullptr;
          if (vkMapMemory(dev, b.memory, 0, VK_WHOLE_SIZE, 0, &p) == VK_SUCCESS) b.host = static_cast<char *>(p);
        }
        VkBufferDeviceAddressInfo da{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, nullptr, b.buffer};
        b.address = vkGetBufferDeviceAddress(dev, &da);
        b.size = bc.size;
        return true;
      }
    vkDestroyBuffer(dev, b.buffer, nullptr);
    b.buffer = VK_NULL_HANDLE;
    return false;
  }
  void destroy(Buf &b) {
    if (b.buffer) vkDestroyBuffer(dev, b.buffer, nullptr);
    if (b.memory) vkFreeMemory(dev, b.memory, nullptr);
    b = Buf{};
  }
  const Buf *find(uint64_t a) {
    auto it = buffers.upper_bound(a);
    if (it == buffers.begin()) return nullptr;
    --it;
    return a - it->first < it->second.size ? &it->second : nullptr;
  }
  // the buffer and offset of an address of the device, or of pinned host memory
  const Buf *place(const void *p, size_t n, size_t *off) {
    uint64_t a = reinterpret_cast<uint64_t>(p);
    const Buf *b = find(a);
    if (!b) {
      auto it = pinned.upper_bound(const_cast<char *>(static_cast<const char *>(p)));
      if (it == pinned.begin()) return nullptr;
      --it;
      b = find(it->second);
      const uint64_t d = static_cast<uint64_t>(static_cast<const char *>(p) - it->first);
      if (!b || d >= b->size) return nullptr;
      a = b->address + d;
    }
    *off = a - b->address;
    return n <= b->size - *off ? b : nullptr;
  }

  // ---- the queue
  uint64_t done() {
    uint64_t v = 0;
    vkGetSemaphoreCounterValue(dev, timeline, &v);
    return v;
  }
  void reclaim() {
    const uint64_t v = done();
    while (!flying.empty() && flying.front().first <= v) { idle.push_back(flying.front().second); flying.pop_front(); }
    while (!dying.empty() && dying.front().first <= v) { destroy(dying.front().second); dying.pop_front(); }
  }
  bool begin() {
    if (cmd) return true;
    reclaim();
    if (idle.empty()) {
      VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
      VkCommandBuffer c;
      if (!ok(vkAllocateCommandBuffers(dev, &ai, &c), "vkAllocateCommandBuffers")) return false;
      idle.push_back(c);
    }
    cmd = idle.back();
    idle.pop_back();
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    return ok(vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer");
  }
  bool submit() {
    if (!cmd) return !lost;
    if (!ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer")) return false;
    VkCommandBufferSubmitInfo ci{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    ci.commandBuffer = cmd;
    VkSemaphoreSubmitInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    si.semaphore = timeline;
    si.value = ++submitted;
    si.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSubmitInfo2 s{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    s.commandBufferInfoCount = 1;
    s.pCommandBufferInfos = &ci;
    s.signalSemaphoreInfoCount = 1;
    s.pSignalSemaphoreInfos = &si;
    flying.push_back({submitted, cmd});
    cmd = VK_NULL_HANDLE;
    waiting = 0;
    return ok(vkQueueSubmit2(queue, 1, &s, VK_NULL_HANDLE), "vkQueueSubmit2");
  }
  void recorded() {
    waiting++;
    if (waiting >= 64 || ((waiting & (waiting - 1)) == 0 && done() == submitted)) submit();
    else recording.notify_one();
  }
  // What is recorded and not submitted starts when the device has done the rest, also if the program does not call again: on CUDA a
  // launch needs no other call to run, and a program may watch pinned memory for what the kernel writes.
  void submitter() {
    std::unique_lock<std::recursive_mutex> l(g_lock);
    while (!stop && !lost) {
      if (!cmd || waiting == 0) { recording.wait(l); continue; }
      const uint64_t v = submitted;
      if (done() >= v) { submit(); continue; }
      l.unlock();
      VkSemaphoreWaitInfo wi{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
      wi.semaphoreCount = 1;
      wi.pSemaphores = &timeline;
      wi.pValues = &v;
      const VkResult w = vkWaitSemaphores(dev, &wi, 100000000);   // not for ever: the end of the program waits for this thread
      l.lock();
      if (w != VK_SUCCESS && w != VK_TIMEOUT) return;   // (the next call of the program tells of it)
    }
  }
  uint64_t now() const { return cmd ? submitted + 1 : submitted; }
  bool wait(uint64_t v) {
    if (v > submitted && !submit()) return false;
    VkSemaphoreWaitInfo wi{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
    wi.semaphoreCount = 1;
    wi.pSemaphores = &timeline;
    wi.pValues = &v;
    return ok(vkWaitSemaphores(dev, &wi, UINT64_MAX), "vkWaitSemaphores");
  }
  bool sync() {
    const bool r = wait(now());
    if (r) { ring_at = 0; collect(); reclaim(); }
    return r;
  }
  void collect() {
    if (timed.empty()) return;
    std::vector<uint64_t> t(next_stamp);
    vkGetQueryPoolResults(dev, stamps, 0, next_stamp, t.size() * 8, t.data(), 8, VK_QUERY_RESULT_64_BIT);
    for (const auto &k : timed) {
      k.second->ms += static_cast<double>(t[k.first + 1] - t[k.first]) * props.limits.timestampPeriod * 1e-6;
      k.second->runs++;
    }
    timed.clear();
    vkResetQueryPool(dev, stamps, 0, next_stamp);
    next_stamp = 0;
  }
  void barrier() {
    VkMemoryBarrier2 m{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    m.srcStageMask = m.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    m.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    m.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    m.dstStageMask |= VK_PIPELINE_STAGE_2_HOST_BIT;   // pinned memory: the host reads what the kernels wrote to it
    m.dstAccessMask |= VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    d.memoryBarrierCount = 1;
    d.pMemoryBarriers = &m;
    vkCmdPipelineBarrier2(cmd, &d);
  }
  // n bytes of the ring, not in use by the device; at most kRing
  char *staging(size_t n, uint64_t *address, size_t *off) {
    size_t at = (ring_at + 15) / 16 * 16;
    if (at + n > kRing) { if (!sync()) return nullptr; at = 0; }
    ring_at = at + n;
    *off = at;
    *address = ring.address + at;
    return ring.host + at;
  }

  // ---- copies
  cudaError_t copy(char *dst, const char *src, size_t n, bool async) {
    if (n == 0) return cudaSuccess;
    size_t doff = 0, soff = 0;
    const Buf *d = place(dst, n, &doff), *s = place(src, n, &soff);
    if (!d && !s) { std::memmove(dst, src, n); return cudaSuccess; }
    if (d && s) {
      if (!begin()) return cudaErrorUnknown;
      barrier();
      VkBufferCopy c{soff, doff, n};
      vkCmdCopyBuffer(cmd, s->buffer, d->buffer, 1, &c);
      recorded();
      const bool host = pinned_host(dst);
      return async || !host ? cudaSuccess : sync() ? cudaSuccess : cudaErrorUnknown;
    }
    for (size_t at = 0; at < n;) {
      const size_t k = std::min(n - at, kRing / 2);
      uint64_t a;
      size_t off;
      char *p = staging(k, &a, &off);
      if (!p) return cudaErrorUnknown;
      if (d) std::memcpy(p, src + at, k);
      if (!begin()) return cudaErrorUnknown;
      barrier();
      VkBufferCopy c{d ? off : soff + at, d ? doff + at : off, k};
      vkCmdCopyBuffer(cmd, d ? ring.buffer : s->buffer, d ? d->buffer : ring.buffer, 1, &c);
      if (!d) {
        barrier();
        waiting++;
        if (!sync()) return cudaErrorUnknown;
        std::memcpy(dst + at, p, k);
      } else {
        recorded();
      }
      at += k;
    }
    return cudaSuccess;
  }
  bool pinned_host(const char *p) {
    auto it = pinned.upper_bound(const_cast<char *>(p));
    if (it == pinned.begin()) return false;
    --it;
    return static_cast<size_t>(p - it->first) < find(it->second)->size;
  }
  cudaError_t fill(char *p, int value, size_t n) {
    if (n == 0) return cudaSuccess;
    size_t off;
    const Buf *b = place(p, n, &off);
    if (!b) return cudaErrorInvalidValue;
    const size_t head = std::min(n, (4 - off % 4) % 4), words = (n - head) / 4 * 4, tail = n - head - words;
    // the bytes at the ends that are no whole word are copied
    const std::string ends(4, static_cast<char>(value));
    if (head) if (cudaError_t e = copy(p, ends.data(), head, true)) return e;
    if (tail) if (cudaError_t e = copy(p + head + words, ends.data(), tail, true)) return e;
    if (words) {
      if (!begin()) return cudaErrorUnknown;
      barrier();
      vkCmdFillBuffer(cmd, b->buffer, off + head, words, static_cast<uint32_t>(value & 255) * 0x01010101u);
      recorded();
    }
    return cudaSuccess;
  }

  // ---- kernels
  void watchdog() {
    for (uint32_t before = 0, told = ~0u, still = 0;; std::this_thread::sleep_for(std::chrono::seconds(1))) {
      const uint32_t now = *reinterpret_cast<volatile uint32_t *>(mark.host);
      std::lock_guard<std::mutex> g(mark_lock);
      marked.erase(marked.begin(), marked.upper_bound(now));
      still = now == before && !marked.empty() ? still + 1 : 0;
      before = now;
      if (still < 5 || told == now) continue;
      told = now;
      int n = 0;
      for (const auto &m : marked) if (n++ < 4) std::fprintf(stderr, "nfcxx vulkan: not done for 5 s (launch %u of %u): %s\n", m.first, marks, m.second.c_str());
    }
  }
  static std::string told(const Launch &l) {
    char s[160];
    std::snprintf(s, sizeof s, " grid %u %u %u block %u %u %u args", l.grid.x, l.grid.y, l.grid.z, l.block.x, l.block.y, l.block.z);
    std::string r = l.kernel->name + s;
    for (const auto &q : l.kernel->params) {
      r += ' ';
      for (uint32_t i = q.second; i-- > 0;) { std::snprintf(s, sizeof s, "%02x", static_cast<unsigned char>(l.args[q.first + i])); r += s; }
    }
    return r;
  }
  VkPipeline pipeline(nfcxx_vk_kernel &k, const dim3 &b, uint32_t smem) {
    const uint32_t words = std::max(1u, ((k.shared + 15) / 16 * 16 * ((k.flags & 2) ? 1 : 0) + ((k.flags & 2) ? smem : k.shared) + 3) / 4);
    const std::vector<uint32_t> key = {b.x * b.y * b.z, b.x, b.y, words, b.z};
    auto it = k.pipelines.find(key);
    if (it != k.pipelines.end()) return it->second;
    if (key[0] == 0 || key[0] > props.limits.maxComputeWorkGroupInvocations || key[0] > props.limits.maxComputeWorkGroupSize[0] || words * 4 > max_shared) return VK_NULL_HANDLE;
    if (!has_warps && k.subgroups) {
      std::fprintf(stderr, "nfcxx vulkan: %s has warp operations, and the device has no subgroups of 32\n", k.name.c_str());
      return VK_NULL_HANDLE;
    }
    VkSpecializationMapEntry e[5];
    for (uint32_t i = 0; i < 5; i++) e[i] = {i, i * 4, 4};
    VkSpecializationInfo si{5, e, 20, key.data()};
    VkPipelineShaderStageRequiredSubgroupSizeCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO, nullptr, 32};
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.flags = VK_PIPELINE_CREATE_DISPATCH_BASE_BIT;
    ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    if (has_warps) ci.stage.pNext = &rs;
    if (has_warps && key[0] % 32 == 0) ci.stage.flags = VK_PIPELINE_SHADER_STAGE_CREATE_REQUIRE_FULL_SUBGROUPS_BIT;
    ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    ci.stage.module = k.module;
    ci.stage.pName = "main";
    ci.stage.pSpecializationInfo = &si;
    ci.layout = layout;
    VkPipeline p = VK_NULL_HANDLE;
    if (!submit()) return VK_NULL_HANDLE;   // the device works on what it has while the driver compiles, which can take seconds
    const auto t = std::chrono::steady_clock::now();
    ok(vkCreateComputePipelines(dev, cache, 1, &ci, nullptr, &p), ("the pipeline of " + k.name).c_str());
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
    compile_ms += ms;
    std::atexit(at_exit);
    if ((trace || watch || profile) && ms > 100) std::fprintf(stderr, "nfcxx vulkan: %.0f ms to compile %s\n", ms, k.name.c_str());
    return k.pipelines[key] = p;
  }
  cudaError_t launch(const Launch &l, bool ordered) {
    nfcxx_vk_kernel &k = *l.kernel;
    const VkPipeline p = l.grid.x && l.grid.y && l.grid.z ? pipeline(k, l.block, l.smem) : VK_NULL_HANDLE;
    if (!p) {
      if (trace || watch) std::fprintf(stderr, "nfcxx vulkan: refused: %s\n", told(l).c_str());
      return cudaErrorInvalidValue;
    }
    struct { uint64_t globals, args; uint32_t grid[3]; char a[228]; } pc;
    pc.globals = k.lib->globals.address;
    pc.args = 0;
    pc.grid[0] = l.grid.x; pc.grid[1] = l.grid.y; pc.grid[2] = l.grid.z;
    uint32_t bytes = 28;
    if (profile && next_stamp + 2 > kStamps && !sync()) return cudaErrorUnknown;   // (before the arguments: it empties the ring)
    if (k.flags & 4) {
      size_t off;
      char *a = staging(l.args.size(), &pc.args, &off);
      if (!a) return cudaErrorUnknown;
      std::memcpy(a, l.args.data(), l.args.size());
    } else if (!l.args.empty()) {
      std::memcpy(pc.a, l.args.data(), l.args.size());
      bytes += static_cast<uint32_t>(l.args.size() + 3) / 4 * 4;
    }
    if (!begin()) return cudaErrorUnknown;
    if (ordered) barrier();
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p);
    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, bytes, &pc);
    if (profile) {
      vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, stamps, next_stamp);
      timed.push_back({next_stamp, &k});
    }
    const auto &max = props.limits.maxComputeWorkGroupCount;   // the counts of one dispatch: a larger grid is several
    for (uint32_t z = 0; z < l.grid.z; z += std::min(max[2], l.grid.z - z))
      for (uint32_t y = 0; y < l.grid.y; y += std::min(max[1], l.grid.y - y))
        for (uint32_t x = 0; x < l.grid.x; x += std::min(max[0], l.grid.x - x))
          vkCmdDispatchBase(cmd, x, y, z, std::min(max[0], l.grid.x - x), std::min(max[1], l.grid.y - y), std::min(max[2], l.grid.z - z));
    if (profile) {
      vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, stamps, next_stamp + 1);
      next_stamp += 2;
    }
    if (watch) {
      { std::lock_guard<std::mutex> g(mark_lock); marked[++marks] = told(l); }
      barrier();
      vkCmdFillBuffer(cmd, mark.buffer, 0, 4, marks);
      waiting++;
      if (!submit()) return cudaErrorUnknown;   // (the host may not see the number before the end of its command buffer)
    }
    if (trace) {   // one kernel at a time, told before it runs: the last one is the one that failed
      std::fprintf(stderr, "nfcxx vulkan: %s\n", told(l).c_str());
      waiting++;
      if (!sync()) return cudaErrorUnknown;
    }
    return lost ? cudaErrorUnknown : cudaSuccess;
  }
};
constexpr const char *Ctx::kExtensions[];

// The kernels by the names that a launch may give: the cudaKernel_t itself and the addresses of its host functions.
std::unordered_map<const void *, nfcxx_vk_kernel *> &named() { static auto *m = new std::unordered_map<const void *, nfcxx_vk_kernel *>; return *m; }
nfcxx_vk_kernel *kernel_of(const void *func) {
  auto it = named().find(func);
  if (it != named().end()) return it->second;
  static auto *told = new std::set<const void *>;
  Dl_info i{};
  if (told->insert(func).second && dladdr(func, &i) && i.dli_fname)
    std::fprintf(stderr, "nfcxx vulkan: no kernel for the host function %s+0x%zx %s\n", i.dli_fname,
                 static_cast<size_t>(static_cast<const char *>(func) - static_cast<const char *>(i.dli_fbase)), i.dli_sname ? i.dli_sname : "");
  return nullptr;
}
std::set<nfcxx_vk_library *> &libraries() { static auto *s = new std::set<nfcxx_vk_library *>; return *s; }

void report() {
  std::vector<const nfcxx_vk_kernel *> ks;
  for (nfcxx_vk_library *l : libraries()) for (auto &k : l->kernels) if (k.second->runs) ks.push_back(k.second.get());
  std::sort(ks.begin(), ks.end(), [](auto *a, auto *b) { return a->ms > b->ms; });
  std::fprintf(stderr, "%10s %8s %10s  kernel\n", "ms", "runs", "us/run");
  for (auto *k : ks) std::fprintf(stderr, "%10.3f %8llu %10.2f  %s\n", k->ms, static_cast<unsigned long long>(k->runs), 1e3 * k->ms / static_cast<double>(k->runs), k->name.c_str());
}

bool ended = false;   // the program ends and the device is gone: every call fails from here on
std::thread &submitting() { static auto *t = new std::thread; return *t; }

// The context, made at the first use, and ended by at_exit.
Ctx *ctx() {
  static Ctx *c = [] {
    Ctx *x = new Ctx;
    if (!x->init()) return static_cast<Ctx *>(nullptr);
    submitting() = std::thread([x] { x->submitter(); });
    std::atexit(at_exit);
    return x;
  }();
  return ended ? nullptr : c;
}

// NVIDIA's driver goes on compiling in threads of its own, with a library that it loads at the first pipeline. When the program
// ends, that library's destructors run before the exit functions registered until then, and the threads read what they freed. So
// this is registered again after each pipeline: the first to run ends the threads with the device.
void at_exit() {
  Ctx *k = ctx();
  if (!k) return;
  { Lock g(g_lock); k->stop = true; }
  k->recording.notify_all();
  submitting().join();
  Lock g(g_lock);
  k->sync();
  if (k->profile) report();
  for (nfcxx_vk_library *l : libraries())
    for (auto &kernel : l->kernels) {
      for (auto &p : kernel.second->pipelines) vkDestroyPipeline(k->dev, p.second, nullptr);
      kernel.second->pipelines.clear();
    }
  vkDestroyDevice(k->dev, nullptr);
  ended = true;
}

cudaError_t pack(Launch &l, void **args) {
  l.args.assign(l.kernel->args, 0);
  for (size_t i = 0; i < l.kernel->params.size(); i++) std::memcpy(l.args.data() + l.kernel->params[i].first, args[i], l.kernel->params[i].second);
  return cudaSuccess;
}

}  // namespace

struct nfcxx_vk_node { Launch launch; std::vector<nfcxx_vk_node *> deps; };
struct nfcxx_vk_graph { std::vector<std::unique_ptr<nfcxx_vk_node>> nodes; };
struct nfcxx_vk_exec {
  std::vector<Launch> launches;                       // in an order in which every node comes after the ones it depends on
  std::vector<std::vector<size_t>> deps;
  std::unordered_map<nfcxx_vk_node *, size_t> index;
};

#define CTX(c) Lock guard(g_lock); Ctx *c = ctx(); if (!c) return fail(cudaErrorNoDevice); \
  if (c->lost) return fail(cudaErrorUnknown)   /* a fault ends the device, as on CUDA */

extern "C" {

const char *cudaGetErrorName(cudaError_t e) {
  switch (e) {
    case cudaSuccess: return "cudaSuccess";
    case cudaErrorInvalidValue: return "cudaErrorInvalidValue";
    case cudaErrorMemoryAllocation: return "cudaErrorMemoryAllocation";
    case cudaErrorNoDevice: return "cudaErrorNoDevice";
    case cudaErrorInvalidDevice: return "cudaErrorInvalidDevice";
    case cudaErrorInvalidKernelImage: return "cudaErrorInvalidKernelImage";
    case cudaErrorInvalidDeviceFunction: return "cudaErrorInvalidDeviceFunction";
    case cudaErrorInvalidSymbol: return "cudaErrorInvalidSymbol";
    case cudaErrorNotReady: return "cudaErrorNotReady";
    case cudaErrorNotSupported: return "cudaErrorNotSupported";
    default: return "cudaErrorUnknown";
  }
}
const char *cudaGetErrorString(cudaError_t e) {
  switch (e) {
    case cudaSuccess: return "no error";
    case cudaErrorInvalidValue: return "invalid argument";
    case cudaErrorMemoryAllocation: return "out of memory";
    case cudaErrorNoDevice: return "no Vulkan device can run the kernels";
    case cudaErrorInvalidDevice: return "invalid device ordinal";
    case cudaErrorInvalidKernelImage: return "device kernel image is invalid";
    case cudaErrorInvalidDeviceFunction: return "invalid device function";
    case cudaErrorInvalidSymbol: return "named symbol not found";
    case cudaErrorNotReady: return "device not ready";
    case cudaErrorNotSupported: return "operation not supported on Vulkan";
    default: return "unknown error";
  }
}
cudaError_t cudaGetLastError(void) { Lock g(g_lock); const cudaError_t e = g_last; g_last = cudaSuccess; return e; }
cudaError_t cudaPeekAtLastError(void) { Lock g(g_lock); return g_last; }

cudaError_t cudaGetDeviceCount(int *n) { Lock g(g_lock); *n = ctx() ? 1 : 0; return *n ? cudaSuccess : fail(cudaErrorNoDevice); }
cudaError_t cudaGetDevice(int *d) { *d = 0; return cudaSuccess; }
cudaError_t cudaSetDevice(int d) { return d == 0 ? cudaSuccess : fail(cudaErrorInvalidDevice); }
cudaError_t cudaDeviceSynchronize(void) { CTX(c); return c->sync() ? cudaSuccess : fail(cudaErrorUnknown); }
cudaError_t cudaDeviceGetAttribute(int *v, cudaDeviceAttr a, int) {
  CTX(c);
  if (a == cudaDevAttrMaxThreadsPerBlock) *v = static_cast<int>(c->props.limits.maxComputeWorkGroupInvocations);
  else if (a == cudaDevAttrMultiProcessorCount) *v = 32;   // Vulkan does not tell
  else return fail(cudaErrorInvalidValue);
  return cudaSuccess;
}
cudaError_t cudaDeviceGetStreamPriorityRange(int *least, int *greatest) { *least = *greatest = 0; return cudaSuccess; }
cudaError_t cudaMemGetInfo(size_t *free_bytes, size_t *total) {
  CTX(c);
  size_t t = 0, used = 0;
  for (uint32_t i = 0; i < c->mem.memoryHeapCount; i++)
    if (c->mem.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) t = std::max<size_t>(t, c->mem.memoryHeaps[i].size);
  for (const auto &b : c->buffers) used += b.second.size;
  *total = t;
  *free_bytes = used < t ? t - used : 0;
  return cudaSuccess;
}

static cudaError_t allocate(void **p, size_t size, bool host) {
  *p = nullptr;
  if (size == 0) return cudaSuccess;
  CTX(c);
  Buf b;
  if (!c->create(size, host, b) || (host && !b.host)) {
    c->sync();   // what was freed is given back
    if (!c->create(size, host, b) || (host && !b.host)) return fail(cudaErrorMemoryAllocation);
  }
  c->buffers[b.address] = b;
  if (host) c->pinned[b.host] = b.address;
  *p = host ? static_cast<void *>(b.host) : reinterpret_cast<void *>(b.address);
  return cudaSuccess;
}
cudaError_t cudaMalloc(void **p, size_t size) { return allocate(p, size, false); }
cudaError_t cudaHostAlloc(void **p, size_t size, unsigned int) { return allocate(p, size, true); }
cudaError_t cudaHostGetDevicePointer(void **device, void *host, unsigned int) {
  CTX(c);
  size_t off;
  const Buf *b = c->place(host, 1, &off);
  if (!b) return fail(cudaErrorInvalidValue);
  *device = reinterpret_cast<void *>(b->address + off);
  return cudaSuccess;
}
cudaError_t cudaPointerGetAttributes(cudaPointerAttributes *a, const void *p) {
  CTX(c);
  size_t off;
  const Buf *b = c->place(p, 1, &off);
  *a = {cudaMemoryTypeUnregistered, -2 /* cudaInvalidDeviceId */, nullptr, nullptr};
  const bool host = b && c->pinned.count(b->host);   // (the host may see device memory as well)
  if (b) *a = {host ? cudaMemoryTypeHost : cudaMemoryTypeDevice, 0, reinterpret_cast<void *>(b->address + off), host ? b->host + off : nullptr};
  return cudaSuccess;
}
cudaError_t cudaFree(void *p) {
  if (!p) return cudaSuccess;
  CTX(c);
  auto it = c->buffers.find(reinterpret_cast<uint64_t>(p));
  if (it == c->buffers.end()) return fail(cudaErrorInvalidValue);
  c->dying.push_back({c->now(), it->second});   // freed when the work given so far is done
  c->buffers.erase(it);
  return cudaSuccess;
}
cudaError_t cudaFreeHost(void *p) {
  if (!p) return cudaSuccess;
  CTX(c);
  auto it = c->pinned.find(static_cast<char *>(p));
  if (it == c->pinned.end()) return fail(cudaErrorInvalidValue);
  void *a = reinterpret_cast<void *>(it->second);
  c->pinned.erase(it);
  return cudaFree(a);
}
cudaError_t cudaMemcpy(void *dst, const void *src, size_t n, cudaMemcpyKind) {
  CTX(c);
  return fail(c->copy(static_cast<char *>(dst), static_cast<const char *>(src), n, false));
}
cudaError_t cudaMemcpyAsync(void *dst, const void *src, size_t n, cudaMemcpyKind, cudaStream_t) {
  CTX(c);
  return fail(c->copy(static_cast<char *>(dst), static_cast<const char *>(src), n, true));
}
cudaError_t cudaMemset(void *p, int v, size_t n) { CTX(c); return fail(c->fill(static_cast<char *>(p), v, n)); }
cudaError_t cudaMemsetAsync(void *p, int v, size_t n, cudaStream_t) { return cudaMemset(p, v, n); }

cudaError_t cudaStreamCreateWithFlags(cudaStream_t *s, unsigned int) { *s = new nfcxx_vk_stream{0}; return cudaSuccess; }
cudaError_t cudaStreamCreate(cudaStream_t *s) { return cudaStreamCreateWithFlags(s, 0); }
cudaError_t cudaStreamDestroy(cudaStream_t s) { delete s; return cudaSuccess; }
cudaError_t cudaStreamSynchronize(cudaStream_t) { return cudaDeviceSynchronize(); }
cudaError_t cudaStreamQuery(cudaStream_t) { CTX(c); c->submit(); return c->done() >= c->submitted ? cudaSuccess : cudaErrorNotReady; }
cudaError_t cudaStreamWaitEvent(cudaStream_t, cudaEvent_t, unsigned int) { return cudaSuccess; }

cudaError_t cudaEventCreateWithFlags(cudaEvent_t *e, unsigned int) { *e = new nfcxx_vk_event; return cudaSuccess; }
cudaError_t cudaEventCreate(cudaEvent_t *e) { return cudaEventCreateWithFlags(e, 0); }
cudaError_t cudaEventRecord(cudaEvent_t e, cudaStream_t) { CTX(c); c->submit(); e->value = c->submitted; return cudaSuccess; }
cudaError_t cudaEventQuery(cudaEvent_t e) { CTX(c); return c->done() >= e->value ? cudaSuccess : cudaErrorNotReady; }
cudaError_t cudaEventSynchronize(cudaEvent_t e) {
  CTX(c);
  if (!c->wait(e->value)) return fail(cudaErrorUnknown);
  return cudaSuccess;
}
cudaError_t cudaEventElapsedTime(float *, cudaEvent_t, cudaEvent_t) { return fail(cudaErrorNotSupported); }
cudaError_t cudaEventDestroy(cudaEvent_t e) { delete e; return cudaSuccess; }

cudaError_t cudaLibraryLoadData(cudaLibrary_t *out, const void *image, void *, void *, unsigned, void *, void *, unsigned) {
  CTX(c);
  const char *p = static_cast<const char *>(image);
  if (std::memcmp(p, "NFCXXVK1", 8) != 0) return fail(cudaErrorInvalidKernelImage);
  uint64_t n;
  std::memcpy(&n, p + 8, 8);
  const char *code = p + 16 + n;
  auto lib = std::make_unique<nfcxx_vk_library>();
  std::istringstream text(std::string(p + 16, n));
  for (std::string l; std::getline(text, l);) {
    std::istringstream f(l);
    std::string what, name;
    f >> what;
    if (what == "kernel") {
      auto k = std::make_unique<nfcxx_vk_kernel>();
      uint64_t off, size;
      char colon;
      f >> k->name >> off >> colon >> size >> k->args >> k->shared >> k->flags;
      for (uint32_t a, b; f >> a >> colon >> b;) k->params.push_back({a, b});
      std::vector<uint32_t> words(size / 4);
      std::memcpy(words.data(), code + off, size);
      k->subgroups = Ctx::uses_subgroups(words);
      words = Ctx::exact(words, c->fma, c->dot2);
      VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, words.size() * 4, words.data()};
      if (!c->ok(vkCreateShaderModule(c->dev, &mi, nullptr, &k->module), "vkCreateShaderModule")) return fail(cudaErrorInvalidKernelImage);
      k->lib = lib.get();
      const std::string key = k->name;
      lib->kernels[key] = std::move(k);
    } else if (what == "var") {
      uint64_t off, size;
      f >> name >> off >> size;
      lib->vars[name] = {off, size};
    } else if (what == "globals") {
      uint64_t size;
      std::string hex;
      f >> size >> hex;
      if (size == 0) continue;
      std::string bytes(size, 0);
      for (uint64_t i = 0; i < size; i++) bytes[i] = static_cast<char>(std::stoi(hex.substr(2 * i, 2), nullptr, 16));
      if (!c->create(size, false, lib->globals)) return fail(cudaErrorMemoryAllocation);
      c->buffers[lib->globals.address] = lib->globals;
      if (cudaError_t e = c->copy(reinterpret_cast<char *>(lib->globals.address), bytes.data(), size, true)) return fail(e);
    }
  }
  libraries().insert(lib.get());
  for (auto &k : lib->kernels) named()[k.second.get()] = k.second.get();
  *out = lib.release();
  return cudaSuccess;
}
void nfcxx_vk_register_kernel(const void *host, cudaKernel_t kernel) {
  Lock g(g_lock);
  named().emplace(host, kernel);
}
const char *nfcxx_vk_kernel_name(const void *func) {
  Lock g(g_lock);
  const auto *k = kernel_of(func);
  return k ? k->name.c_str() : nullptr;
}
cudaError_t cudaLibraryGetKernel(cudaKernel_t *k, cudaLibrary_t lib, const char *name) {
  Lock g(g_lock);
  auto it = lib->kernels.find(name);
  if (it == lib->kernels.end()) return fail(cudaErrorInvalidSymbol);
  *k = it->second.get();
  return cudaSuccess;
}
cudaError_t cudaLibraryGetGlobal(void **address, size_t *bytes, cudaLibrary_t lib, const char *name) {
  Lock g(g_lock);
  auto it = lib->vars.find(name);
  if (it == lib->vars.end()) return fail(cudaErrorInvalidSymbol);
  if (address) *address = reinterpret_cast<void *>(lib->globals.address + it->second.first);
  if (bytes) *bytes = it->second.second;
  return cudaSuccess;
}
cudaError_t cudaLibraryUnload(cudaLibrary_t lib) {
  CTX(c);
  if (!c->sync()) return fail(cudaErrorUnknown);
  for (auto it = named().begin(); it != named().end();) it = it->second->lib == lib ? named().erase(it) : std::next(it);
  for (auto &k : lib->kernels) {
    for (auto &p : k.second->pipelines) vkDestroyPipeline(c->dev, p.second, nullptr);
    vkDestroyShaderModule(c->dev, k.second->module, nullptr);
  }
  c->buffers.erase(lib->globals.address);
  c->destroy(lib->globals);
  libraries().erase(lib);
  delete lib;
  return cudaSuccess;
}

cudaError_t cudaFuncGetAttributes(cudaFuncAttributes *a, const void *func) {
  CTX(c);
  const auto *k = kernel_of(func);
  if (!k) return fail(cudaErrorInvalidDeviceFunction);
  *a = {};
  a->sharedSizeBytes = k->shared;
  a->maxThreadsPerBlock = static_cast<int>(c->props.limits.maxComputeWorkGroupInvocations);
  a->maxDynamicSharedSizeBytes = static_cast<int>(c->max_shared - k->shared);
  return cudaSuccess;
}
cudaError_t cudaKernelSetAttributeForDevice(cudaKernel_t, cudaFuncAttribute, int, int) { return cudaSuccess; }   // nothing to raise
cudaError_t cudaOccupancyMaxActiveBlocksPerMultiprocessor(int *blocks, const void *func, int block_size, size_t smem) {
  CTX(c);
  const auto *k = kernel_of(func);
  if (!k) return fail(cudaErrorInvalidDeviceFunction);
  if (block_size <= 0) return fail(cudaErrorInvalidValue);
  const size_t shared = k->shared + smem;
  *blocks = std::max(1, 1024 / block_size);
  if (shared) *blocks = std::max(1, std::min<int>(*blocks, static_cast<int>(c->max_shared / shared)));
  return cudaSuccess;
}
cudaError_t cudaLaunchKernelExC(const cudaLaunchConfig_t *cfg, const void *func, void **args) {
  CTX(c);
  for (unsigned i = 0; i < cfg->numAttrs; i++)   // Vulkan does not promise that all blocks run at once
    if (cfg->attrs[i].id == cudaLaunchAttributeCooperative && cfg->attrs[i].val.cooperative) return fail(cudaErrorNotSupported);
  Launch l;
  l.kernel = kernel_of(func);
  if (!l.kernel) return fail(cudaErrorInvalidDeviceFunction);
  l.grid = cfg->gridDim;
  l.block = cfg->blockDim;
  l.smem = static_cast<uint32_t>(cfg->dynamicSmemBytes);
  pack(l, args);
  const cudaError_t e = c->launch(l, true);
  if (e == cudaSuccess) c->recorded();
  return fail(e);
}
cudaError_t cudaLaunchKernel(const void *func, dim3 grid, dim3 block, void **args, size_t smem, cudaStream_t stream) {
  cudaLaunchConfig_t cfg{};
  cfg.gridDim = grid;
  cfg.blockDim = block;
  cfg.dynamicSmemBytes = smem;
  cfg.stream = stream;
  return cudaLaunchKernelExC(&cfg, func, args);
}
cudaError_t cudaLaunchCooperativeKernel(const void *, dim3, dim3, void **, size_t, cudaStream_t) { return fail(cudaErrorNotSupported); }

cudaError_t cudaGraphCreate(cudaGraph_t *g, unsigned int) { *g = new nfcxx_vk_graph; return cudaSuccess; }
cudaError_t cudaGraphDestroy(cudaGraph_t g) { delete g; return cudaSuccess; }
static cudaError_t node_launch(Launch &l, const cudaKernelNodeParams *p) {
  Lock g(g_lock);
  nfcxx_vk_kernel *k = kernel_of(p->func);
  if (!k) return fail(cudaErrorInvalidDeviceFunction);
  l.kernel = k;
  l.grid = p->gridDim;
  l.block = p->blockDim;
  l.smem = p->sharedMemBytes;
  pack(l, p->kernelParams);
  return cudaSuccess;
}
cudaError_t cudaGraphAddKernelNode(cudaGraphNode_t *node, cudaGraph_t g, const cudaGraphNode_t *deps, size_t n, const cudaKernelNodeParams *p) {
  auto made = std::make_unique<nfcxx_vk_node>();
  if (cudaError_t e = node_launch(made->launch, p)) return e;
  g->nodes.push_back(std::move(made));
  *node = g->nodes.back().get();
  (*node)->deps.assign(deps, deps + n);
  return cudaSuccess;
}
cudaError_t cudaGraphKernelNodeSetParams(cudaGraphNode_t node, const cudaKernelNodeParams *p) { return node_launch(node->launch, p); }
cudaError_t cudaGraphKernelNodeSetAttribute(cudaGraphNode_t, cudaKernelNodeAttributeID, const cudaKernelNodeAttrValue *) { return cudaSuccess; }
cudaError_t cudaGraphInstantiate(cudaGraphExec_t *exec, cudaGraph_t g, unsigned int) {
  // a node is added after the ones it names, so the order of the nodes is one of the orders to run them in
  auto x = std::make_unique<nfcxx_vk_exec>();
  for (const auto &n : g->nodes) {
    std::vector<size_t> d;
    for (nfcxx_vk_node *p : n->deps) {
      auto it = x->index.find(p);
      if (it == x->index.end()) return fail(cudaErrorInvalidValue);
      d.push_back(it->second);
    }
    x->index[n.get()] = x->launches.size();
    x->launches.push_back(n->launch);
    x->deps.push_back(d);
  }
  *exec = x.release();
  return cudaSuccess;
}
cudaError_t cudaGraphExecKernelNodeSetParams(cudaGraphExec_t exec, cudaGraphNode_t node, const cudaKernelNodeParams *p) {
  auto it = exec->index.find(node);
  if (it == exec->index.end()) return fail(cudaErrorInvalidValue);
  return node_launch(exec->launches[it->second], p);
}
cudaError_t cudaGraphLaunch(cudaGraphExec_t exec, cudaStream_t) {
  CTX(c);
  size_t since = 0;   // the nodes from here on are not waited for yet; the first one waits for what came before the graph
  for (size_t i = 0; i < exec->launches.size(); i++) {
    const auto &d = exec->deps[i];
    const bool ordered = i == 0 || std::any_of(d.begin(), d.end(), [&](size_t k) { return k >= since; });
    if (ordered) since = i;
    if (cudaError_t e = c->launch(exec->launches[i], ordered)) return fail(e);
  }
  c->recorded();
  return cudaSuccess;
}
cudaError_t cudaGraphExecDestroy(cudaGraphExec_t exec) { delete exec; return cudaSuccess; }

}  // extern "C"
