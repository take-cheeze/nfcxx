// Shokado runtime for lib/sycl (docs/notes/sycl-shokado.md): the transport of rt_pipe.hpp (the seven operations of the WebGPU
// path) over a Vulkan compute device, running kernels that Shokado (https://github.com/shokado/shokado) compiled from the
// Bento of scripts/pathb-bento-emit.rb. rt_pipe.hpp includes this file instead of its pipe to tests/sycl/server.cjs when
// NFCXX_SYCL_SHOKADO is defined, and keeps everything above the transport (USM, buffers, the backend functions).
//
// The memory model is the WebGPU path's: a device address is HEAP_BASE plus a byte offset into one storage buffer (binding 0),
// the closure is copied into a second one (binding 1), and the push constants are the global range and the work-group offset
// of a split dispatch (32 bytes). The Bento is a template whose work-group size, local_accessor words and static base are
// filled in here: each distinct (kernel, work-group size, local words) is compiled once with Shokado's tools (bto-c, then
// skd-llc --target=spirv) on its first dispatch.
//
// Environment: NFCXX_SYCL_IMAGE   path prefix of the files scripts/sycl-build.rb wrote (PREFIX.bento, PREFIX.man)
//              NFCXX_SHOKADO      Shokado's build directory: bin/bto-c, bin/skd-llc, std.sbc (default: the NFCXX_SHOKADO_DIR
//                                 macro of the build, build/shokado)
//              NFCXX_SYCL_HEAP_MB the heap size (default 512, capped by the device's maxStorageBufferRange)
//              NFCXX_SYCL_TRACE=1 log each compile and dispatch on stderr
#ifndef NFCXX_SYCL_RT_SHOKADO_HPP
#define NFCXX_SYCL_RT_SHOKADO_HPP

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include <unistd.h>
#include <sys/wait.h>
#include <vulkan/vulkan.h>

namespace sycl {
namespace detail {

inline constexpr unsigned heap_base = 0x10000000u;   // the device address of heap byte 0 (HEAP_BASE in the Bento)

class rt_pipe {
 public:
  static rt_pipe &get() {
    static rt_pipe r;
    return r;
  }
  unsigned alloc(unsigned bytes) {
    unsigned n = bytes < 16 ? 16 : (bytes + 15) & ~15u;
    for (auto it = free_.begin(); it != free_.end(); ++it) {
      if (it->second < n) continue;
      unsigned off = it->first, left = it->second - n;
      free_.erase(it);
      if (left) free_[off + n] = left;
      used_[off] = n;
      return heap_base + off;
    }
    return 0;
  }
  void write(unsigned addr, const void *data, unsigned n) {
    idle();
    std::memcpy(host_ + (addr - heap_base), data, n);
  }
  void read(unsigned addr, void *dst, unsigned n) {
    idle();
    std::memcpy(dst, host_ + (addr - heap_base), n);
  }
  void dispatch(const char *key, const void *closure, unsigned closure_bytes, const unsigned *g, const unsigned *l, unsigned lmem) {
    auto k = kernels_.find(key);
    if (k == kernels_.end()) {
      std::string have;
      for (auto &e : kernels_) have += "    " + e.first + "\n";
      fail("no kernel for the closure type " + std::string(key) + "\n  the device image has:\n" + have);
    }
    if (k->second.size && k->second.size != closure_bytes)
      fail("the closure of " + std::string(key) + " is " + std::to_string(closure_bytes) + " bytes on the host but " +
           std::to_string(k->second.size) + " in the device pass (compile the host side with nfcxx)");
    if (closure_bytes > clos_size_) fail("the kernel's captured state is " + std::to_string(closure_bytes) + " bytes; the limit is " + std::to_string(clos_size_));
    check_limits(l, lmem, k->second.wgs);
    VkPipeline pipe = pipeline(k->second.entry, l, lmem, k->second.wgs);
    unsigned slot = take_slot();
    if (closure_bytes) std::memcpy(clos_host_ + slot * clos_size_, closure, closure_bytes);
    uint32_t dyn = slot * clos_size_;
    // at most maxComputeWorkGroupCount groups per dimension: larger ranges run as several dispatches, with the group offset
    // in the push constants (the kernel adds it to its group id)
    uint32_t n[3], lim[3];
    for (int d = 0; d < 3; d++) { n[d] = (g[d] + l[d] - 1) / l[d]; lim[d] = limits_.maxComputeWorkGroupCount[d]; }
    if (trace_) std::fprintf(stderr, "sycl shokado: dispatch %s global %u,%u,%u local %u,%u,%u closure %u bytes\n", k->second.entry.c_str(), g[0], g[1], g[2], l[0], l[1], l[2], closure_bytes);
    VkCommandBuffer cb = begin(slot);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set_, 1, &dyn);
    for (uint32_t oz = 0; oz < n[2]; oz += lim[2])
      for (uint32_t oy = 0; oy < n[1]; oy += lim[1])
        for (uint32_t ox = 0; ox < n[0]; ox += lim[0]) {
          uint32_t push[8] = {g[0], g[1], g[2], (uint32_t)(heap_size_ / 4 - 1), ox, oy, oz, arena_hi_};   // [3]: the heap's last word (ld32 clamps to it)
          vkCmdPushConstants(cb, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, push);
          vkCmdDispatch(cb, std::min(lim[0], n[0] - ox), std::min(lim[1], n[1] - oy), std::min(lim[2], n[2] - oz));
          VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
          mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
          mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
          vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        }
    submit(slot);
  }
  unsigned wait() {
    idle();
    uint32_t flag;
    std::memcpy(&flag, host_ + 4, 4);
    if (flag) std::memset(host_ + 4, 0, 4);
    return flag;
  }
  void release(unsigned addr) {
    auto it = used_.find(addr - heap_base);
    if (it == used_.end()) return;
    unsigned off = it->first, n = it->second;
    used_.erase(it);
    auto nx = free_.lower_bound(off);
    if (nx != free_.end() && off + n == nx->first) { n += nx->second; free_.erase(nx); }
    auto pv = free_.lower_bound(off);
    if (pv != free_.begin()) {
      --pv;
      if (pv->first + pv->second == off) { pv->second += n; return; }
    }
    free_[off] = n;
  }
  unsigned heap_bytes() { return (unsigned)heap_size_; }
  std::string device_name() const { return device_name_; }
  // max_compute_units: Vulkan has no core count of its own, so it comes from a vendor extension (NVIDIA's SM count, AMD's
  // compute units); without one (lavapipe, Intel) it is 1, as on the WebGPU and Vulkan paths
  unsigned compute_units() const { return compute_units_ ? compute_units_ : 1; }
  // the high word of the USM arena's host address (rt_pipe.hpp's usm_state): a kernel that stores a heap pointer writes it as
  // the pointer's high word, so the host can follow the pointer
  void set_arena_hi(unsigned hi) { arena_hi_ = hi; }

 private:
  struct kernel { std::string entry; unsigned size, wgs; };   // wgs: the words of its work-group statics

  rt_pipe() {
    const char *prefix = std::getenv("NFCXX_SYCL_IMAGE");
#ifdef NFCXX_SYCL_IMAGE_PREFIX
    if (!prefix) prefix = NFCXX_SYCL_IMAGE_PREFIX;
#endif
    const char *dir = std::getenv("NFCXX_SHOKADO");
#ifdef NFCXX_SHOKADO_DIR
    if (!dir) dir = NFCXX_SHOKADO_DIR;
#endif
    if (!prefix || !dir) fail("set NFCXX_SYCL_IMAGE (see scripts/sycl-build.rb) and NFCXX_SHOKADO (scripts/setup-shokado.sh)");
    tools_ = dir;
    trace_ = std::getenv("NFCXX_SYCL_TRACE") && std::string(std::getenv("NFCXX_SYCL_TRACE")) == "1";
    read_template(std::string(prefix) + ".bento");
    read_manifest(std::string(prefix) + ".man");
    init_device();
  }
  ~rt_pipe() {
    if (!dev_) return;
    vkDeviceWaitIdle(dev_);
    for (auto &p : pipes_) vkDestroyPipeline(dev_, p.second, nullptr);
    if (tmp_.size()) {
      std::string cmd = tmp_;
      for (const char *e : {"/k.bento", "/k.sbc", "/k.spv", "/k.log"}) unlink((cmd + e).c_str());
      rmdir(tmp_.c_str());
    }
  }
  [[noreturn]] static void fail(const std::string &why) {
    std::fprintf(stderr, "sycl: Shokado runtime: %s\n", why.c_str());
    std::exit(70);
  }
  static void check(VkResult r, const char *what) {
    if (r != VK_SUCCESS) fail(std::string(what) + " failed (VkResult " + std::to_string((int)r) + ")");
  }
  static std::string slurp(const std::string &path) {
    std::FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) fail("cannot read " + path);
    std::string s;
    char buf[65536];
    size_t k;
    while ((k = std::fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, k);
    std::fclose(f);
    return s;
  }

  void read_template(const std::string &path) {
    template_ = slurp(path);
    shuffles_ = template_.find("const SH_WORDS: u32 = WG_ITEMS;") != std::string::npos;
  }

  void read_manifest(const std::string &path) {
    std::string text = slurp(path);
    size_t at = 0;
    while (at < text.size()) {
      size_t e = text.find('\n', at);
      if (e == std::string::npos) e = text.size();
      std::string line = text.substr(at, e - at);
      at = e + 1;
      std::vector<std::string> f;
      size_t s = 0;
      for (;;) {
        size_t t = line.find('\t', s);
        f.push_back(line.substr(s, t == std::string::npos ? std::string::npos : t - s));
        if (t == std::string::npos) break;
        s = t + 1;
      }
      if (f.size() >= 3 && f[0] == "S") { static_size_ = std::strtoul(f[1].c_str(), nullptr, 10); static_hex_ = f[2]; }
      else if (f.size() >= 3 && f[0] == "R") relocs_.push_back({std::strtoul(f[1].c_str(), nullptr, 10), std::strtoul(f[2].c_str(), nullptr, 10)});
      else if (f.size() >= 3 && !f[0].empty()) kernels_[f[1]] = kernel{f[0], (unsigned)std::strtoul(f[2].c_str(), nullptr, 10), f.size() >= 4 ? (unsigned)std::strtoul(f[3].c_str(), nullptr, 10) : 0};
    }
  }

  // ---- the device

  void query_compute_units(uint32_t api) {
    if (api < VK_API_VERSION_1_1) return;
    uint32_t n = 0;
    vkEnumerateDeviceExtensionProperties(pd_, nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> ext(n);
    vkEnumerateDeviceExtensionProperties(pd_, nullptr, &n, ext.data());
    auto has = [&](const char *name) {
      for (auto &e : ext) if (std::strcmp(e.extensionName, name) == 0) return true;
      return false;
    };
    VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    VkPhysicalDeviceShaderSMBuiltinsPropertiesNV nv{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_SM_BUILTINS_PROPERTIES_NV};
    VkPhysicalDeviceShaderCorePropertiesAMD amd{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_CORE_PROPERTIES_AMD};
    if (has(VK_NV_SHADER_SM_BUILTINS_EXTENSION_NAME)) p2.pNext = &nv;
    else if (has(VK_AMD_SHADER_CORE_PROPERTIES_EXTENSION_NAME)) p2.pNext = &amd;
    else return;
    vkGetPhysicalDeviceProperties2(pd_, &p2);
    if (p2.pNext == &nv) compute_units_ = nv.shaderSMCount;
    else compute_units_ = amd.shaderEngineCount * amd.shaderArraysPerEngineCount * amd.computeUnitsPerShaderArray;
  }

  VkBuffer make_buffer(VkDeviceSize size, VkDeviceMemory *mem, void **host) {
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = size;
    bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkBuffer b;
    check(vkCreateBuffer(dev_, &bci, nullptr, &b), "vkCreateBuffer");
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(dev_, b, &mr);
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(pd_, &mp);
    const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    int mt = -1;
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
      if ((mr.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) { mt = (int)i; break; }
    if (mt < 0) fail("no host-visible coherent memory");
    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = (uint32_t)mt;
    check(vkAllocateMemory(dev_, &mai, nullptr, mem), "vkAllocateMemory");
    check(vkBindBufferMemory(dev_, b, *mem, 0), "vkBindBufferMemory");
    check(vkMapMemory(dev_, *mem, 0, VK_WHOLE_SIZE, 0, host), "vkMapMemory");
    std::memset(*host, 0, size);
    return b;
  }

  void init_device() {
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    check(vkCreateInstance(&ici, nullptr, &inst_), "vkCreateInstance");
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(inst_, &n, nullptr);
    if (n == 0) fail("no Vulkan device");
    std::vector<VkPhysicalDevice> pds(n);
    vkEnumeratePhysicalDevices(inst_, &n, pds.data());
    pd_ = pds[0];
    uint32_t qn = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(pd_, &qn, nullptr);
    std::vector<VkQueueFamilyProperties> qp(qn);
    vkGetPhysicalDeviceQueueFamilyProperties(pd_, &qn, qp.data());
    qf_ = qn;
    for (uint32_t i = 0; i < qn; i++)
      if (qp[i].queueFlags & VK_QUEUE_COMPUTE_BIT) { qf_ = i; break; }
    if (qf_ == qn) fail("no compute queue");
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(pd_, &props);
    limits_ = props.limits;
    device_name_ = props.deviceName;
    query_compute_units(props.apiVersion);
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = qf_;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    // 64-bit integers (Shokado writes the Int64 capability when the Bento has u64 or i64): enabled when the device has them
    VkPhysicalDeviceFeatures have{}, want{};
    vkGetPhysicalDeviceFeatures(pd_, &have);
    want.shaderInt64 = have.shaderInt64;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.pEnabledFeatures = &want;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    check(vkCreateDevice(pd_, &dci, nullptr, &dev_), "vkCreateDevice");
    vkGetDeviceQueue(dev_, qf_, 0, &queue_);
    if (limits_.maxPushConstantsSize < 32) fail("the device takes fewer than 32 bytes of push constants");

    // the heap (HEAP_BASE + its size must stay below the 0x40000000 tag bit) and the closure buffer
    uint64_t mb = std::getenv("NFCXX_SYCL_HEAP_MB") ? std::strtoull(std::getenv("NFCXX_SYCL_HEAP_MB"), nullptr, 10) : 512;
    heap_size_ = std::min<uint64_t>({mb << 20, (uint64_t)limits_.maxStorageBufferRange & ~(uint64_t)15, 768ull << 20});
    void *h = nullptr, *c = nullptr;
    heap_buf_ = make_buffer(heap_size_, &heap_mem_, &h);
    host_ = (uint8_t *)h;
    if (clos_size_ % limits_.minStorageBufferOffsetAlignment) fail("the device's storage buffer offset alignment is above 4096");
    clos_buf_ = make_buffer(clos_size_ * slots_, &clos_mem_, &c);
    clos_host_ = (uint8_t *)c;
    free_[8192] = (unsigned)heap_size_ - 8192;   // [0, 8192): the trap flag in word 1

    VkDescriptorSetLayoutBinding b[2] = {};
    for (uint32_t i = 0; i < 2; i++) {
      b[i].binding = i;
      b[i].descriptorType = i ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      b[i].descriptorCount = 1;
      b[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo dl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dl.bindingCount = 2;
    dl.pBindings = b;
    check(vkCreateDescriptorSetLayout(dev_, &dl, nullptr, &dsl_), "vkCreateDescriptorSetLayout");
    VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, 32};
    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &dsl_;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &pcr;
    check(vkCreatePipelineLayout(dev_, &plci, nullptr, &layout_), "vkCreatePipelineLayout");
    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 1}};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets = 1;
    dp.poolSizeCount = 2;
    dp.pPoolSizes = ps;
    check(vkCreateDescriptorPool(dev_, &dp, nullptr, &dpool_), "vkCreateDescriptorPool");
    VkDescriptorSetAllocateInfo dsa{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    dsa.descriptorPool = dpool_;
    dsa.descriptorSetCount = 1;
    dsa.pSetLayouts = &dsl_;
    check(vkAllocateDescriptorSets(dev_, &dsa, &set_), "vkAllocateDescriptorSets");
    VkDescriptorBufferInfo bi[2] = {{heap_buf_, 0, VK_WHOLE_SIZE}, {clos_buf_, 0, clos_size_}};   // the closure: one slot, picked by the dynamic offset
    VkWriteDescriptorSet wd[2] = {};
    for (uint32_t i = 0; i < 2; i++) {
      wd[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      wd[i].dstSet = set_;
      wd[i].dstBinding = i;
      wd[i].descriptorCount = 1;
      wd[i].descriptorType = b[i].descriptorType;
      wd[i].pBufferInfo = &bi[i];
    }
    vkUpdateDescriptorSets(dev_, 2, wd, 0, nullptr);
    VkCommandPoolCreateInfo cpci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = qf_;
    check(vkCreateCommandPool(dev_, &cpci, nullptr, &pool_), "vkCreateCommandPool");
    VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cbai.commandPool = pool_;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = slots_;
    check(vkAllocateCommandBuffers(dev_, &cbai, cb_), "vkAllocateCommandBuffers");
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    for (unsigned i = 0; i < slots_; i++) check(vkCreateFence(dev_, &fci, nullptr, &fence_[i]), "vkCreateFence");

    // the statics: the constant tables and globals of the kernels, relocated to device addresses
    if (static_size_) {
      statics_ = alloc((unsigned)static_size_);
      if (!statics_) fail("no heap room for the static region");
      std::vector<uint8_t> img(static_size_, 0);
      for (size_t i = 0; i + 1 < static_hex_.size() && i / 2 < img.size(); i += 2)
        img[i / 2] = (uint8_t)std::strtoul(static_hex_.substr(i, 2).c_str(), nullptr, 16);
      for (auto &r : relocs_) {
        uint32_t v[2] = {statics_ + (uint32_t)r.second, 0};
        std::memcpy(&img[r.first], v, 8);
      }
      write(statics_, img.data(), (unsigned)img.size());
    }
  }

  void check_limits(const unsigned *l, unsigned lmem, unsigned wgs) const {
    uint64_t total = 1;
    for (int d = 0; d < 3; d++) {
      if (l[d] > limits_.maxComputeWorkGroupSize[d]) fail("a work-group of " + std::to_string(l[d]) + " work-items in one dimension; the device allows " + std::to_string(limits_.maxComputeWorkGroupSize[d]));
      total *= l[d];
    }
    if (total > limits_.maxComputeWorkGroupInvocations)
      fail("a work-group of " + std::to_string(total) + " work-items; the device allows " + std::to_string(limits_.maxComputeWorkGroupInvocations));
    // the group algorithms' 256 scratch words, one word per work-item when a kernel shuffles (the sub-group emulation), and
    // the work-group statics
    uint64_t kept = 1024 + (shuffles_ ? 4 * total : 0) + 4 * (uint64_t)wgs;
    if (lmem + kept > limits_.maxComputeSharedMemorySize)
      fail(std::to_string(lmem) + " bytes of local memory (plus " + std::to_string(kept) + " kept for the group algorithms, sub-group shuffles and work-group statics) exceed the device limit of " + std::to_string(limits_.maxComputeSharedMemorySize));
  }

  // ---- compiling the template with Shokado

  static std::string replace_all(std::string s, const std::string &from, const std::string &to) {
    for (size_t at = 0; (at = s.find(from, at)) != std::string::npos; at += to.size()) s.replace(at, from.size(), to);
    return s;
  }

  void run(const std::vector<std::string> &argv) {
    std::string log = tmp_ + "/k.log";
    pid_t pid = fork();
    if (pid < 0) fail("fork");
    if (pid == 0) {
      std::FILE *f = std::freopen(log.c_str(), "w", stderr);
      (void)f;
      dup2(2, 1);
      std::vector<char *> a;
      for (auto &s : argv) a.push_back(const_cast<char *>(s.c_str()));
      a.push_back(nullptr);
      execv(a[0], a.data());
      std::fprintf(stderr, "cannot run %s\n", a[0]);
      _exit(127);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) fail(argv[0] + " failed:\n" + slurp(log));
  }

  std::vector<uint32_t> compile(const std::string &entry, const unsigned *l, unsigned words, unsigned wgs) {
    if (tmp_.empty()) {
      char t[] = "/tmp/nfcxx-shokado-XXXXXX";
      if (!mkdtemp(t)) fail("mkdtemp");
      tmp_ = t;
    }
    std::string src = template_;
    src = replace_all(src, "@WGX@", std::to_string(l[0]));
    src = replace_all(src, "@WGY@", std::to_string(l[1]));
    src = replace_all(src, "@WGZ@", std::to_string(l[2]));
    src = replace_all(src, "@WG_WORDS@", std::to_string(words));
    src = replace_all(src, "@WGS_WORDS@", std::to_string(wgs));
    src = replace_all(src, "@STATIC_BASE@", std::to_string(statics_ ? statics_ : 0));
    std::FILE *f = std::fopen((tmp_ + "/k.bento").c_str(), "wb");
    if (!f) fail("cannot write " + tmp_ + "/k.bento");
    std::fwrite(src.data(), 1, src.size(), f);
    std::fclose(f);
    run({tools_ + "/bin/bto-c", "-i", tools_, "-o", tmp_ + "/k.sbc", tmp_ + "/k.bento"});
    run({tools_ + "/bin/skd-llc", "--target=spirv", "--opt", "--entry=" + entry, "-o", tmp_ + "/k.spv", tmp_ + "/k.sbc"});
    std::string spv = slurp(tmp_ + "/k.spv");
    std::vector<uint32_t> code(spv.size() / 4);
    std::memcpy(code.data(), spv.data(), code.size() * 4);
    return code;
  }

  VkPipeline pipeline(const std::string &entry, const unsigned *l, unsigned lmem, unsigned wgs) {
    unsigned words = lmem ? (lmem + 3) / 4 : 1;
    std::string k = entry + "/" + std::to_string(l[0]) + "," + std::to_string(l[1]) + "," + std::to_string(l[2]) + "/" + std::to_string(words);
    auto it = pipes_.find(k);
    if (it != pipes_.end()) return it->second;
    if (trace_) std::fprintf(stderr, "sycl shokado: compiling %s\n", k.c_str());
    std::vector<uint32_t> code = compile(entry, l, words, wgs);
    VkShaderModuleCreateInfo smci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    smci.codeSize = code.size() * 4;
    smci.pCode = code.data();
    VkShaderModule m;
    check(vkCreateShaderModule(dev_, &smci, nullptr, &m), "vkCreateShaderModule");
    VkComputePipelineCreateInfo cpci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpci.stage.module = m;
    cpci.stage.pName = entry.c_str();
    cpci.layout = layout_;
    VkPipeline p;
    check(vkCreateComputePipelines(dev_, VK_NULL_HANDLE, 1, &cpci, nullptr, &p), "vkCreateComputePipelines");
    vkDestroyShaderModule(dev_, m, nullptr);
    pipes_[k] = p;
    return p;
  }

  // ---- submission: a ring of slots_ slots, each a command buffer, a fence and a closure slot (the closure binding's dynamic
  // offset), so up to slots_ dispatches are in flight and the host does not wait between kernels. Each command buffer starts
  // with a compute-to-compute barrier, which orders it after every earlier submission to the queue (the kernels of a queue
  // see each other's writes, as in order). The host waits for all of them before it touches the heap (idle).

  unsigned take_slot() {
    unsigned slot = next_;
    next_ = (next_ + 1) % slots_;
    wait_slot(slot);
    return slot;
  }
  void wait_slot(unsigned slot) {
    if (!busy_[slot]) return;
    check(vkWaitForFences(dev_, 1, &fence_[slot], VK_TRUE, UINT64_MAX), "vkWaitForFences");
    check(vkResetFences(dev_, 1, &fence_[slot]), "vkResetFences");
    busy_[slot] = false;
  }
  VkCommandBuffer begin(unsigned slot) {
    VkCommandBuffer cb = cb_[slot];
    check(vkResetCommandBuffer(cb, 0), "vkResetCommandBuffer");
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(cb, &bi), "vkBeginCommandBuffer");
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    return cb;
  }
  void submit(unsigned slot) {
    check(vkEndCommandBuffer(cb_[slot]), "vkEndCommandBuffer");
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb_[slot];
    check(vkQueueSubmit(queue_, 1, &si, fence_[slot]), "vkQueueSubmit");
    busy_[slot] = true;
  }
  void idle() {
    for (unsigned i = 0; i < slots_; i++) wait_slot(i);
  }

  std::string template_, tools_, tmp_, static_hex_;
  std::map<std::string, kernel> kernels_;
  std::map<std::string, VkPipeline> pipes_;
  std::vector<std::pair<unsigned long, unsigned long>> relocs_;
  unsigned long static_size_ = 0;
  unsigned statics_ = 0, arena_hi_ = 0;
  bool trace_ = false, shuffles_ = false;
  static constexpr unsigned slots_ = 8;
  bool busy_[slots_] = {};
  unsigned next_ = 0;
  std::map<unsigned, unsigned> free_, used_;   // heap offset => bytes
  VkInstance inst_ = VK_NULL_HANDLE;
  VkPhysicalDevice pd_ = VK_NULL_HANDLE;
  VkDevice dev_ = VK_NULL_HANDLE;
  VkQueue queue_ = VK_NULL_HANDLE;
  uint32_t qf_ = 0;
  VkPhysicalDeviceLimits limits_{};
  VkBuffer heap_buf_ = VK_NULL_HANDLE, clos_buf_ = VK_NULL_HANDLE;
  VkDeviceMemory heap_mem_ = VK_NULL_HANDLE, clos_mem_ = VK_NULL_HANDLE;
  uint64_t heap_size_ = 0;
  std::string device_name_;
  unsigned compute_units_ = 0;
  static constexpr unsigned clos_size_ = 4096;
  uint8_t *host_ = nullptr, *clos_host_ = nullptr;
  VkDescriptorSetLayout dsl_ = VK_NULL_HANDLE;
  VkDescriptorPool dpool_ = VK_NULL_HANDLE;
  VkDescriptorSet set_ = VK_NULL_HANDLE;
  VkPipelineLayout layout_ = VK_NULL_HANDLE;
  VkCommandPool pool_ = VK_NULL_HANDLE;
  VkCommandBuffer cb_[slots_] = {};
  VkFence fence_[slots_] = {};
};

}  // namespace detail
}  // namespace sycl

#endif
