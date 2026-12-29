// Vulkan runtime for lib/sycl: the backend functions of sycl.hpp over one compute queue. The kernels are the SPIR-V module of
// scripts/pathb-spirv-emit.rb (PREFIX.spv, with PREFIX.man beside it); the buffers, the closures, the statics, the
// per-invocation stacks and the work-group memory are all in one device-local heap, addressed by 64-bit device addresses
// (VK_KHR_buffer_device_address, which Vulkan 1.2 has in core).
//
// Memory. The heap is host-visible and coherent, so the host reads and writes it through a mapping. A device address and
// the mapping's address are the same number on some implementations (lavapipe is one); then a USM pointer is valid on both
// sides and kernels may capture it, which is what the USM tests need. On other implementations USM is refused (SYCL buffers
// and accessors work everywhere: they only need device addresses, which the runtime gets from the driver).
//
// Device memory (NFCXX_SYCL_DEVICE_DATA, set by <amp.h>). Data the host only copies in and out need not be in the heap: a
// discrete GPU reads system memory across the bus. device_alloc takes blocks of device-local memory, which the host reaches
// by device_upload and device_download through a staging piece of the heap; the closure, the statics and a dispatch's
// stacks go there too. Without device-local memory, or with NFCXX_SYCL_DEVICE_MEMORY=0, all of it stays in the heap.
//
// Dispatch. Each dispatch is submitted and waited for before the next (an in-order queue, the simple way). The flag word at
// the start of the heap holds the first failed check's code; it is read after every dispatch. A dispatch whose stacks and
// work-group memory do not fit the heap's largest free block runs as slabs, one dispatch each (see dispatch()).
//
// Environment: NFCXX_SYCL_IMAGE (the prefix; defaults to the NFCXX_SYCL_IMAGE_PREFIX macro of the build).
#ifndef NFCXX_SYCL_RT_VULKAN_HPP
#define NFCXX_SYCL_RT_VULKAN_HPP

#include <vulkan/vulkan.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace sycl {
namespace detail {

// The push constant block of scripts/pathb-spirv-emit.rb (PUSH_MEMBERS): offsets as the SPIR-V module has them.
struct vk_push {
  uint64_t closure, statics, stack, local, flag;
  uint32_t gx, gy, gz, nx, ny, nz, stack_bytes, local_stride, local_user, ox, oy, oz;
  uint64_t hlo, hsize, dbase;   // the heap: host address, size, device address (USM pointers, see PUSH_MEMBERS)
};
static_assert(sizeof(vk_push) == 112, "push block layout");
constexpr uint32_t vk_push_size = 112;

// The free and the used ranges of one piece of memory, by offset; `base` is its device address.
struct vk_ranges {
  std::map<uint64_t, uint64_t> free_, used_;
  // align: a power of two; the address (not only the offset) is a multiple of it. A block's skipped head stays free.
  bool take(uint64_t base, uint64_t bytes, uint64_t align, uint64_t *out) {
    for (auto it = free_.begin(); it != free_.end(); ++it) {
      const uint64_t start = it->first, size = it->second;
      const uint64_t off = ((base + start + align - 1) & ~(align - 1)) - base;
      if (off - start + bytes > size) continue;
      const uint64_t left = start + size - (off + bytes);
      free_.erase(it);
      if (off > start) free_[start] = off - start;
      if (left) free_[off + bytes] = left;
      used_[off] = bytes;
      *out = off;
      return true;
    }
    return false;
  }
  void give(uint64_t off) {
    auto u = used_.find(off);
    if (u == used_.end()) return;
    uint64_t n = u->second;
    used_.erase(u);
    free_[off] = n;
    // coalesce neighbours
    auto nx = free_.find(off + n);
    if (nx != free_.end()) { free_[off] += nx->second; free_.erase(nx); }
    auto it = free_.find(off);
    if (it != free_.begin()) {
      auto pv = std::prev(it);
      if (pv->first + pv->second == it->first) { pv->second += it->second; free_.erase(it); }
    }
  }
  uint64_t largest_free() const {
    uint64_t m = 0;
    for (const auto &f : free_) m = std::max(m, f.second);
    return m;
  }
};

class vk_rt {
 public:
  static vk_rt &get() {
    static vk_rt r;
    return r;
  }

  // ---- heap
  uint64_t alloc(uint64_t bytes, uint64_t align = 16) {
    bytes = bytes ? (bytes + 15) & ~uint64_t(15) : 16;
    uint64_t off = 0;
    if (heap_.take(dev_base_, bytes, align < 16 ? 16 : align, &off)) return dev_base_ + off;
    fail("out of device memory (the heap is " + std::to_string(heap_size_ >> 20) + " MB; the stacks of a dispatch take "
         "invocations times stack bytes)");
    return 0;
  }
  void release(uint64_t addr) {
    if (addr) heap_.give(addr - dev_base_);
  }
  uint64_t largest_free() const { return heap_.largest_free(); }

  // ---- device memory
  // 0 when there is none to have: the caller takes the heap.
  uint64_t device_alloc(uint64_t bytes) {
    std::lock_guard<std::recursive_mutex> guard(lock_);
    if (device_type_ < 0) return 0;
    bytes = bytes ? (bytes + 255) & ~uint64_t(255) : 256;
    uint64_t off = 0;
    for (auto &b : blocks_)
      if (b->ranges.take(b->base, bytes, 256, &off)) return b->base + off;
    dev_block *b = new_block(std::max<uint64_t>(bytes, block_bytes));
    if (!b && bytes < block_bytes) b = new_block(bytes);
    if (b && b->ranges.take(b->base, bytes, 256, &off)) return b->base + off;
    return 0;
  }
  void device_free(uint64_t addr) {
    std::lock_guard<std::recursive_mutex> guard(lock_);
    for (size_t i = 0; i < blocks_.size(); i++) {
      dev_block &b = *blocks_[i];
      if (addr < b.base || addr - b.base >= b.size) continue;
      b.ranges.give(addr - b.base);
      // a block made for one large allocation goes back to the driver; the usual ones are kept for the next
      if (b.ranges.used_.empty() && b.size > block_bytes) {
        vkDestroyBuffer(dev_, b.buf, nullptr);
        vkFreeMemory(dev_, b.mem, nullptr);
        blocks_.erase(blocks_.begin() + i);
      }
      return;
    }
  }
  // a small piece (64 KB at most) for the next dispatch's own command buffer: no submission of its own
  void update_at_launch(uint64_t addr, const void *src, uint64_t n) {
    std::lock_guard<std::recursive_mutex> guard(lock_);
    updates_.push_back({addr, std::vector<uint32_t>((n + 3) / 4)});
    std::memcpy(updates_.back().words.data(), src, n);
  }
  void device_upload(uint64_t addr, const void *src, uint64_t n) { staged(addr, const_cast<void *>(src), n, true); }
  void device_download(uint64_t addr, void *dst, uint64_t n) { staged(addr, dst, n, false); }

  // a check that failed in the kernel sets the flag: the program stops with the reason
  void check_flag() {
    uint32_t flag = 0;
    std::memcpy(&flag, at(dev_base_), 4);
    if (flag) {
      static const char *why[] = {"", "integer division by zero or INT_MIN / -1", "shift count out of range", "index out of bounds",
                                  "null pointer dereference", "trap or unreachable", "float to integer conversion out of range",
                                  "a write to the kernel's captured state"};
      std::fprintf(stderr, "sycl: a kernel trapped: %s\n", flag < 8 ? why[flag] : "unknown");
      std::exit(71);
    }
  }
  uint8_t *at(uint64_t addr) const {
    if (addr < dev_base_ || addr - dev_base_ >= heap_size_) fail("device address outside the heap");
    return host_ + (addr - dev_base_);
  }
  // a host address in the heap (every USM allocation is one)
  bool in_heap(const void *p) const {
    uintptr_t a = (uintptr_t)p;
    return a >= (uintptr_t)host_ && a - (uintptr_t)host_ < heap_size_;
  }
  uint64_t dev_of(const void *p) const { return dev_base_ + ((uintptr_t)p - (uintptr_t)host_); }
  uint64_t dev_base() const { return dev_base_; }

  // ---- dispatch
  void dispatch(const std::string &key, const void *closure, unsigned closure_bytes, const unsigned *g, const unsigned *l,
                unsigned lmem, buffer_state **bufs, int nbufs, const int *modes) {
    std::lock_guard<std::recursive_mutex> guard(lock_);
    auto it = kernels_.find(key);
    if (it == kernels_.end()) {
      std::fprintf(stderr, "sycl: no kernel for the closure type %s (the image has %d)\n", key.c_str(), (int)kernels_.size());
      std::exit(3);
    }
    if (closure_bytes != it->second.closure_size && it->second.closure_size) {
      std::fprintf(stderr, "sycl: the closure of %s is %u bytes on the host but %u in the device pass (build with the same "
                   "compiler on both sides)\n", key.c_str(), closure_bytes, it->second.closure_size);
      std::exit(5);
    }
    if (closure_bytes > 4096) fail("the kernel's captured state is larger than 4096 bytes");
    check_limits(g, l, lmem);
    for (int i = 0; i < nbufs; i++) sync_up(bufs[i], modes[i]);
    uint32_t ng[3], gs[3];
    uint64_t invocations = 1, groups = 1;
    for (int d = 0; d < 3; d++) {
      uint32_t n = l[d] ? (g[d] + l[d] - 1) / l[d] : 1;
      ng[d] = n;
      gs[d] = g[d];
      invocations *= (uint64_t)n * l[d];
      groups *= n;
    }
    // a grid with more groups in a dimension than the device takes is submitted in slices, each starting at its first group
    uint32_t lim[3];
    for (int d = 0; d < 3; d++) lim[d] = limits_.maxComputeWorkGroupCount[d];
    uint64_t stride = (uint64_t(lmem) + 1024 + wgs_bytes_ + 15) & ~uint64_t(15);
    // the stacks and the work-group memory of the grid: one slab when they fit the heap's largest free block, otherwise
    // several launches. A slab is a run of groups along the outermost dimension with more than one group (sd), with
    // every group below sd and one group of each dimension above it: consecutive groups in the linear group index (x
    // fastest). The emitter numbers stacks and local memory over the whole grid, group by group (the offsets ox/oy/oz are in that index), so
    // each slab's bases are biased by the slab's first index and the region holds just the slab. Inside a slab, the
    // device's group-count limit still tiles the slab's range.
    uint64_t room = largest_free();
    int sd = 0;
    for (int d = 2; d >= 0; d--) if (ng[d] > 1) { sd = d; break; }
    uint64_t inv_group = (uint64_t)l[0] * l[1] * l[2];
    uint64_t per_group = inv_group * stack_bytes_ + stride;
    // the groups in the dimensions below d: one group along d takes them all
    auto below = [&](int d) { uint64_t b = 1; for (int e = 0; e < d; e++) b *= ng[e]; return b; };
    // when even one group along sd does not fit (with all the groups below it), the slab moves to the next dimension
    // inward; the dimensions above it then run one group per slab
    if (invocations * stack_bytes_ + groups * stride > room)
      while (sd > 0 && below(sd) * per_group > room) sd--;
    uint64_t inner = below(sd);
    uint64_t outer = 1;   // the groups of the dimensions above sd, one per slab
    for (int e = sd + 1; e < 3; e++) outer *= ng[e];
    uint32_t per_slab = ng[sd];   // groups along sd in one slab
    if (invocations * stack_bytes_ + groups * stride > room) {
      uint64_t fit = room / (inner * per_group);
      per_slab = fit >= 1 ? (uint32_t)std::min<uint64_t>(fit, ng[sd]) : 1;
    }
    const uint64_t chunks = (ng[sd] + per_slab - 1) / per_slab;   // slabs along sd for each group above it
    std::memset(at(dev_base_ + 0), 0, 4);   // the flag
    if (closure_dev_) {   // submit() writes it into device memory
      if (closure_bytes) update_at_launch(closure_dev_, closure, closure_bytes);
    } else {
      std::memcpy(at(closure_addr()), closure, closure_bytes);
    }
    VkPipeline pipe = pipeline(it->second.entry, l);
    for (uint64_t step = 0; step < outer * chunks; step++) {
      // og: the group of each dimension above sd (the linear group index puts x fastest, as the emitter does)
      const uint64_t above = step / chunks;
      uint32_t og[3] = {0, 0, 0};
      { uint64_t r = above; for (int e = sd + 1; e < 3; e++) { og[e] = (uint32_t)(r % ng[e]); r /= ng[e]; } }
      uint32_t s0 = (uint32_t)(step % chunks) * per_slab;
      uint32_t cnt = std::min(per_slab, ng[sd] - s0);
      uint64_t first_group = (above * ng[sd] + s0) * inner;
      uint64_t slab_groups = (uint64_t)cnt * inner;
      uint64_t slab_stack = slab_groups * inv_group * stack_bytes_;
      // the stacks: one piece of device memory, kept and grown, or else the heap
      const uint64_t need = slab_stack + slab_groups * stride;
      if (closure_dev_ && need > scratch_bytes_) {
        device_free(scratch_);
        scratch_ = device_alloc(need);
        scratch_bytes_ = scratch_ ? need : 0;
      }
      const uint64_t region = need <= scratch_bytes_ ? scratch_ : alloc(need);
      vk_push p{};
      p.closure = closure_dev_ ? closure_dev_ : closure_addr();
      p.statics = statics_;
      p.stack = region - first_group * inv_group * stack_bytes_;   // biased: the slab's first invocation is at region
      p.local = region + slab_stack - first_group * stride;
      p.flag = dev_base_;
      p.hlo = (uint64_t)(uintptr_t)host_;
      p.hsize = heap_size_;
      p.dbase = dev_base_;
      p.gx = gs[0]; p.gy = gs[1]; p.gz = gs[2];
      p.nx = ng[0]; p.ny = ng[1]; p.nz = ng[2];
      p.stack_bytes = stack_bytes_;
      p.local_stride = (uint32_t)stride;
      p.local_user = lmem;
      // the slab's range of groups: [lo, hi) per dimension
      uint32_t lo[3] = {0, 0, 0}, hi[3] = {ng[0], ng[1], ng[2]};
      lo[sd] = s0;
      hi[sd] = s0 + cnt;
      for (int e = sd + 1; e < 3; e++) { lo[e] = og[e]; hi[e] = og[e] + 1; }
      // 64-bit counters: the device's limit can be 2^32 - 1 (RADV), and a 32-bit ox += lim wraps below the slab's first group
      for (uint64_t oz = lo[2]; oz < hi[2]; oz += lim[2])
        for (uint64_t oy = lo[1]; oy < hi[1]; oy += lim[1])
          for (uint64_t ox = lo[0]; ox < hi[0]; ox += lim[0]) {
            p.ox = (uint32_t)ox;
            p.oy = (uint32_t)oy;
            p.oz = (uint32_t)oz;
            uint32_t tc[3] = {(uint32_t)std::min<uint64_t>(lim[0], hi[0] - ox), (uint32_t)std::min<uint64_t>(lim[1], hi[1] - oy),
                              (uint32_t)std::min<uint64_t>(lim[2], hi[2] - oz)};
            submit(pipe, &p, tc);
          }
      if (region != scratch_) release(region);
      check_flag();
    }
    updates_.clear();
    for (int i = 0; i < nbufs; i++) if (modes[i] & 2) { bufs[i]->dev_valid = true; bufs[i]->host_valid = false; }
  }

  // ---- buffer copies: the device copy is valid after a kernel that writes it; the host copy after a read
  void write(uint64_t addr, const void *src, uint64_t n) { std::memcpy(at(addr), src, n); }
  void read(uint64_t addr, void *dst, uint64_t n) { std::memcpy(dst, at(addr), n); }

  void sync_up(buffer_state *s, int mode) {
    if (s->dev == 0) return;
    if ((mode & 1) && !s->dev_valid && s->host_valid) {
      write(s->dev, s->host, s->bytes);
      s->dev_valid = true;
    }
  }

  void sync_down(buffer_state *s) {
    if (s->dev == 0 || s->host_valid) return;
    read(s->dev, s->host, s->bytes);
    s->host_valid = true;
  }


 private:
  static constexpr uint64_t block_bytes = 64 << 20;
  struct dev_block {
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    uint64_t base = 0, size = 0;
    vk_ranges ranges;
  };

  dev_block *new_block(uint64_t size) {
    std::unique_ptr<dev_block> b(new dev_block);
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = size;
    bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(dev_, &bci, nullptr, &b->buf) != VK_SUCCESS) return nullptr;
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(dev_, b->buf, &mr);
    VkMemoryAllocateFlagsInfo mfi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    mfi.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.pNext = &mfi;
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = (uint32_t)device_type_;
    if (!(mr.memoryTypeBits & (1u << device_type_)) || vkAllocateMemory(dev_, &mai, nullptr, &b->mem) != VK_SUCCESS) {
      vkDestroyBuffer(dev_, b->buf, nullptr);
      return nullptr;
    }
    check(vkBindBufferMemory(dev_, b->buf, b->mem, 0), "vkBindBufferMemory (device memory)");
    VkBufferDeviceAddressInfo bi{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    bi.buffer = b->buf;
    b->base = vkGetBufferDeviceAddress(dev_, &bi);
    b->size = size;
    // the kernels translate any address in the heap's host range (see PUSH_MEMBERS in the emitter): a block must not be there
    const uint64_t host = (uint64_t)(uintptr_t)host_;
    if (!identity_ && host < b->base + size && b->base < host + heap_size_) {
      vkDestroyBuffer(dev_, b->buf, nullptr);
      vkFreeMemory(dev_, b->mem, nullptr);
      return nullptr;
    }
    b->ranges.free_[0] = size;
    blocks_.push_back(std::move(b));
    return blocks_.back().get();
  }

  const dev_block *block_of(uint64_t addr) const {
    for (const auto &b : blocks_)
      if (addr >= b->base && addr - b->base < b->size) return b.get();
    fail("an address outside device memory");
  }

  // a copy between the host and device memory, in pieces through the heap
  void staged(uint64_t addr, void *host, uint64_t n, bool up) {
    if (!n) return;
    std::lock_guard<std::recursive_mutex> guard(lock_);
    const dev_block *b = block_of(addr);
    if (n > b->size - (addr - b->base)) fail("a copy outside device memory");
    const uint64_t room = largest_free() & ~uint64_t(15);
    const uint64_t piece = std::max<uint64_t>(std::min(std::min<uint64_t>((n + 15) & ~uint64_t(15), uint64_t(16) << 20), room), 16);
    const uint64_t stage = alloc(piece);
    for (uint64_t done = 0; done < n; done += piece) {
      const uint64_t len = std::min(piece, n - done);
      char *h = static_cast<char *>(host) + done;
      const uint64_t heap_off = stage - dev_base_, dev_off = addr - b->base + done;
      if (up) {
        std::memcpy(at(stage), h, len);
        copy(heap_buf_, heap_off, b->buf, dev_off, len);
      } else {
        copy(b->buf, dev_off, heap_buf_, heap_off, len);
        std::memcpy(h, at(stage), len);
      }
    }
    release(stage);
  }

  VkCommandBuffer begin_commands() {
    VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cbai.commandPool = pool_;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    VkCommandBuffer cb;
    check(vkAllocateCommandBuffers(dev_, &cbai, &cb), "vkAllocateCommandBuffers");
    VkCommandBufferBeginInfo bbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cb, &bbi);
    return cb;
  }
  void run_commands(VkCommandBuffer cb) {
    vkEndCommandBuffer(cb);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    check(vkQueueSubmit(queue_, 1, &si, fence_), "vkQueueSubmit");
    check(vkWaitForFences(dev_, 1, &fence_, VK_TRUE, UINT64_MAX), "vkWaitForFences");
    vkResetFences(dev_, 1, &fence_);
  }
  static void barrier(VkCommandBuffer cb, VkPipelineStageFlags from, VkAccessFlags wrote, VkPipelineStageFlags to, VkAccessFlags reads) {
    VkMemoryBarrier m{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    m.srcAccessMask = wrote;
    m.dstAccessMask = reads;
    vkCmdPipelineBarrier(cb, from, to, 0, 1, &m, 0, nullptr, 0, nullptr);
  }
  void copy(VkBuffer from, uint64_t from_off, VkBuffer to, uint64_t to_off, uint64_t n) {
    VkCommandBuffer cb = begin_commands();
    barrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
    VkBufferCopy region{from_off, to_off, n};
    vkCmdCopyBuffer(cb, from, to, 1, &region);
    barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT,
            VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_HOST_READ_BIT);
    run_commands(cb);
    vkFreeCommandBuffers(dev_, pool_, 1, &cb);
  }

  struct kernel_info {
    std::string entry;
    uint32_t closure_size;
  };

  vk_rt() {
    const char *prefix = std::getenv("NFCXX_SYCL_IMAGE");
#ifdef NFCXX_SYCL_IMAGE_PREFIX
    if (!prefix) prefix = NFCXX_SYCL_IMAGE_PREFIX;
#endif
    if (!prefix) fail("set NFCXX_SYCL_IMAGE (see scripts/sycl-build.rb)");
    read_manifest(std::string(prefix) + ".man");
    init_device(std::string(prefix) + ".spv");
  }

  [[noreturn]] void fail(const std::string &why) const {
    std::fprintf(stderr, "sycl: Vulkan runtime: %s\n", why.c_str());
    std::exit(70);
  }

  void check(VkResult r, const char *what) const {
    if (r != VK_SUCCESS) fail(std::string(what) + " failed (VkResult " + std::to_string((int)r) + ")");
  }

  void read_manifest(const std::string &path) {
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) fail("cannot read " + path);
    // a line of any length: the statics line (S) holds the whole static region in hex, often more than one buffer
    auto next_line = [&](std::string &s) {
      s.clear();
      char buf[4096];
      while (std::fgets(buf, sizeof buf, f)) {
        s += buf;
        if (s.back() == '\n') return true;
      }
      return !s.empty();
    };
    std::string hex, s;
    while (next_line(s)) {
      while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
      if (s.size() >= 2 && s[0] == 'k' && s.find('\t') != std::string::npos) {
        size_t a = s.find('\t'), b = s.find('\t', a + 1);
        std::string key = s.substr(a + 1, b - a - 1);
        kernels_[key] = kernel_info{s.substr(0, a), (uint32_t)std::strtoul(s.c_str() + b + 1, nullptr, 10)};
      } else if (s.size() > 2 && s[0] == 'T' && s[1] == '\t') {
        stack_bytes_ = (uint32_t)std::strtoul(s.c_str() + 2, nullptr, 10);
      } else if (s.size() > 2 && s[0] == 'L' && s[1] == '\t') {
        wgs_bytes_ = (uint32_t)std::strtoul(s.c_str() + 2, nullptr, 10);   // the work-group statics of a group
      } else if (s.size() > 2 && s[0] == 'S' && s[1] == '\t') {
        size_t a = s.find('\t', 2);
        static_size_ = std::strtoull(s.c_str() + 2, nullptr, 10);
        hex = s.substr(a + 1);
      } else if (s.size() > 2 && s[0] == 'R' && s[1] == '\t') {
        size_t a = s.find('\t', 2);
        relocs_.push_back({std::strtoull(s.c_str() + 2, nullptr, 10), std::strtoull(s.c_str() + a + 1, nullptr, 10)});
      }
    }
    std::fclose(f);
    static_hex_ = hex;
  }

  void init_device(const std::string &spv_path) {
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_2;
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

    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    f12.bufferDeviceAddress = VK_TRUE;
    f12.vulkanMemoryModel = VK_TRUE;
    f12.vulkanMemoryModelDeviceScope = VK_TRUE;
    VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    f2.pNext = &f12;
    f2.features.shaderInt64 = VK_TRUE;
    f2.features.shaderFloat64 = VK_TRUE;
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = qf_;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.pNext = &f2;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    check(vkCreateDevice(pd_, &dci, nullptr, &dev_), "vkCreateDevice (needs bufferDeviceAddress, Int64, Float64, the Vulkan memory model)");
    vkGetDeviceQueue(dev_, qf_, 0, &queue_);

    // the heap
    heap_size_ = (std::getenv("NFCXX_SYCL_HEAP_MB") ? std::strtoull(std::getenv("NFCXX_SYCL_HEAP_MB"), nullptr, 10) : 1024) << 20;
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = heap_size_;
    bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    check(vkCreateBuffer(dev_, &bci, nullptr, &heap_buf_), "vkCreateBuffer");
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(dev_, heap_buf_, &mr);
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(pd_, &mp);
    const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    int mt = -1;
    VkMemoryPropertyFlags prefer = 0;
#ifdef NFCXX_SYCL_CACHED_HEAP
    // <amp.h> copies results back from the heap with memcpy, and a discrete GPU's uncached host memory reads ~100x slower
    prefer = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
#endif
    for (VkMemoryPropertyFlags need : {want | prefer, want}) {
      for (uint32_t i = 0; mt < 0 && i < mp.memoryTypeCount; i++)
        if ((mr.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & need) == need) mt = (int)i;
    }
    if (mt < 0) fail("no host-visible coherent memory for the heap");
    VkMemoryAllocateFlagsInfo mfi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    mfi.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.pNext = &mfi;
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = (uint32_t)mt;
    check(vkAllocateMemory(dev_, &mai, nullptr, &heap_mem_), "vkAllocateMemory (heap)");
    check(vkBindBufferMemory(dev_, heap_buf_, heap_mem_, 0), "vkBindBufferMemory");
    void *p = nullptr;
    check(vkMapMemory(dev_, heap_mem_, 0, VK_WHOLE_SIZE, 0, &p), "vkMapMemory");
    host_ = (uint8_t *)p;
    VkBufferDeviceAddressInfo bi{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    bi.buffer = heap_buf_;
    dev_base_ = vkGetBufferDeviceAddress(dev_, &bi);
    identity_ = dev_base_ == (uint64_t)(uintptr_t)host_;
    // A USM pointer is translated between its host and device forms by a range test (see PUSH_MEMBERS in the emitter), which
    // needs the two heap ranges apart.
    if (!identity_ && (uint64_t)(uintptr_t)host_ < dev_base_ + heap_size_ && dev_base_ < (uint64_t)(uintptr_t)host_ + heap_size_)
      fail("the heap's host and device address ranges overlap on this driver; USM cannot be translated");
    if (limits_.maxPushConstantsSize < vk_push_size)
      fail("the device takes " + std::to_string(limits_.maxPushConstantsSize) + " bytes of push constants; " + std::to_string(vk_push_size) + " are needed");
    heap_.free_[8192] = heap_size_ - 8192;   // [0, 8192): the flag at 0, the closure slot at 256

    // the module and the layout
    std::FILE *f = std::fopen(spv_path.c_str(), "rb");
    if (!f) fail("cannot read " + spv_path);
    std::vector<uint32_t> words;
    uint32_t w;
    while (std::fread(&w, 4, 1, f) == 1) words.push_back(w);
    std::fclose(f);
    // lavapipe keeps NaN and infinity unasked, and Mesa 25.2's folds 0 / x to 0 when a module asks it to with
    // SignedZeroInfNanPreserve (sycl-build.rb --amp), even for x = 0: drop that execution mode there
    if (props.vendorID == VK_VENDOR_ID_MESA)
      for (size_t i = 5; i < words.size() && words[i] >> 16; ) {
        const uint32_t count = words[i] >> 16, op = words[i] & 0xffff;
        if (op == 16 && count == 4 && words[i + 2] == 4461) words.erase(words.begin() + i, words.begin() + i + count);
        else i += count;
      }
    VkShaderModuleCreateInfo smci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    smci.codeSize = words.size() * 4;
    smci.pCode = words.data();
    check(vkCreateShaderModule(dev_, &smci, nullptr, &module_), "vkCreateShaderModule");
    VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, vk_push_size};
    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &pcr;
    check(vkCreatePipelineLayout(dev_, &plci, nullptr, &layout_), "vkCreatePipelineLayout");
    VkCommandPoolCreateInfo cpci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    cpci.queueFamilyIndex = qf_;
    check(vkCreateCommandPool(dev_, &cpci, nullptr, &pool_), "vkCreateCommandPool");
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    check(vkCreateFence(dev_, &fci, nullptr, &fence_), "vkCreateFence");
    // NFCXX_SYCL_VK_TIMING=1: each dispatch's GPU time (timestamp queries), summed and reported at exit
    timing_ = std::getenv("NFCXX_SYCL_VK_TIMING") != nullptr && limits_.timestampPeriod > 0;
    if (timing_) {
      VkQueryPoolCreateInfo qpci{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
      qpci.queryType = VK_QUERY_TYPE_TIMESTAMP;
      qpci.queryCount = 2;
      check(vkCreateQueryPool(dev_, &qpci, nullptr, &qpool_), "vkCreateQueryPool");
    }

#ifdef NFCXX_SYCL_DEVICE_DATA
    // device-local memory: a type the host does not map, if there is one
    const char *use = std::getenv("NFCXX_SYCL_DEVICE_MEMORY");
    if (!use || std::strcmp(use, "0") != 0) {
      for (VkMemoryPropertyFlags avoid : {(VkMemoryPropertyFlags)VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, (VkMemoryPropertyFlags)0})
        for (uint32_t i = 0; device_type_ < 0 && i < mp.memoryTypeCount; i++) {
          const VkMemoryPropertyFlags f = mp.memoryTypes[i].propertyFlags;
          if ((mr.memoryTypeBits & (1u << i)) && (f & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) && !(f & avoid)) device_type_ = (int)i;
        }
      closure_dev_ = device_alloc(4096);
    }
#endif

    // the statics: the constant tables and globals, relocated to device addresses
    if (static_size_) {
      statics_ = closure_dev_ ? device_alloc(static_size_) : 0;
      const bool in_device = statics_ != 0;
      if (!in_device) statics_ = alloc(static_size_);
      std::vector<uint8_t> img(static_size_, 0);
      for (size_t i = 0; i + 1 < static_hex_.size() && i / 2 < img.size(); i += 2)
        img[i / 2] = (uint8_t)std::strtoul(static_hex_.substr(i, 2).c_str(), nullptr, 16);
      for (auto &r : relocs_) {
        uint64_t v = statics_ + r.second;
        std::memcpy(&img[r.first], &v, 8);
      }
      if (in_device) device_upload(statics_, img.data(), img.size());
      else write(statics_, img.data(), img.size());
    }
  }

  void check_limits(const unsigned *g, const unsigned *l, unsigned lmem) const {
    uint64_t total = 1;
    for (int d = 0; d < 3; d++) {
      if (l[d] > limits_.maxComputeWorkGroupSize[d]) fail("a work-group of " + std::to_string(l[d]) + " work-items in one dimension; the device allows " + std::to_string(limits_.maxComputeWorkGroupSize[d]));
      total *= l[d];
    }
    if (total > limits_.maxComputeWorkGroupInvocations)
      fail("a work-group of " + std::to_string(total) + " work-items; the device allows " + std::to_string(limits_.maxComputeWorkGroupInvocations) + " (device::get_info<max_work_group_size>)");
    if (uint64_t(lmem) + 1024 + wgs_bytes_ > limits_.maxComputeSharedMemorySize && (lmem > 0 || wgs_bytes_ > 0))
      fail(std::to_string(uint64_t(lmem) + wgs_bytes_) + " bytes of local memory and work-group statics; the device allows " + std::to_string(limits_.maxComputeSharedMemorySize));
  }

  uint64_t closure_addr() const { return dev_base_ + 256; }

  VkPipeline pipeline(const std::string &entry, const unsigned *l) {
    std::string k = entry + "/" + std::to_string(l[0]) + "/" + std::to_string(l[1]) + "/" + std::to_string(l[2]);
    auto it = pipes_.find(k);
    if (it != pipes_.end()) return it->second;
    uint32_t sv[3] = {l[0], l[1], l[2]};
    VkSpecializationMapEntry me[3];
    for (uint32_t i = 0; i < 3; i++) me[i] = VkSpecializationMapEntry{i, i * 4, 4};
    VkSpecializationInfo si{3, me, sizeof sv, sv};
    VkComputePipelineCreateInfo cpci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpci.stage.module = module_;
    cpci.stage.pName = entry.c_str();
    cpci.stage.pSpecializationInfo = &si;
    cpci.layout = layout_;
    VkPipeline p;
    check(vkCreateComputePipelines(dev_, VK_NULL_HANDLE, 1, &cpci, nullptr, &p), "vkCreateComputePipelines");
    pipes_[k] = p;
    return p;
  }

  void submit(VkPipeline pipe, const vk_push *p, const uint32_t *ng) {
    VkCommandBuffer cb = begin_commands();
    for (const update &u : updates_) {
      const dev_block *block = block_of(u.addr);
      vkCmdUpdateBuffer(cb, block->buf, u.addr - block->base, u.words.size() * 4, u.words.data());
    }
    if (!updates_.empty())
      barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
              VK_ACCESS_SHADER_READ_BIT);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    vkCmdPushConstants(cb, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof *p, p);
    if (timing_) {   // two timestamps around the dispatch: the GPU's own time for it
      vkCmdResetQueryPool(cb, qpool_, 0, 2);
      vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, qpool_, 0);
    }
    vkCmdDispatch(cb, ng[0], ng[1], ng[2]);
    if (timing_) vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qpool_, 1);
    run_commands(cb);
    if (timing_) {
      uint64_t t[2] = {0, 0};
      check(vkGetQueryPoolResults(dev_, qpool_, 0, 2, sizeof t, t, sizeof t[0], VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT),
            "vkGetQueryPoolResults");
      gpu_ns_ += (double)(t[1] - t[0]) * (double)limits_.timestampPeriod;
      launches_++;
    }
    vkFreeCommandBuffers(dev_, pool_, 1, &cb);
  }

 public:
  ~vk_rt() {
    if (timing_ && launches_)
      std::fprintf(stderr, "nfcxx vulkan: %llu dispatches, GPU time %.4f ms per dispatch (NFCXX_SYCL_VK_TIMING)\n",
                   (unsigned long long)launches_, gpu_ns_ / 1e6 / (double)launches_);
  }
  std::string device_name() const { return device_name_; }
  bool identity_ = false;

 private:
  VkInstance inst_ = VK_NULL_HANDLE;
  VkPhysicalDevice pd_ = VK_NULL_HANDLE;
  VkDevice dev_ = VK_NULL_HANDLE;
  VkQueue queue_ = VK_NULL_HANDLE;
  uint32_t qf_ = 0;
  VkBuffer heap_buf_ = VK_NULL_HANDLE;
  VkDeviceMemory heap_mem_ = VK_NULL_HANDLE;
  VkShaderModule module_ = VK_NULL_HANDLE;
  VkPipelineLayout layout_ = VK_NULL_HANDLE;
  VkCommandPool pool_ = VK_NULL_HANDLE;
  VkFence fence_ = VK_NULL_HANDLE;
  VkQueryPool qpool_ = VK_NULL_HANDLE;
  bool timing_ = false;
  double gpu_ns_ = 0;
  uint64_t launches_ = 0;
  VkPhysicalDeviceLimits limits_{};
  std::string device_name_;
  uint8_t *host_ = nullptr;
  uint64_t dev_base_ = 0;
  uint64_t heap_size_ = 0;
  vk_ranges heap_;
  std::vector<std::unique_ptr<dev_block>> blocks_;
  int device_type_ = -1;   // the memory type of the blocks; none: everything is in the heap
  uint64_t closure_dev_ = 0, scratch_ = 0, scratch_bytes_ = 0;
  struct update {
    uint64_t addr;
    std::vector<uint32_t> words;
  };
  std::vector<update> updates_;   // writes into device memory that the next dispatch's command buffer makes first
  std::recursive_mutex lock_;   // the queue and the allocators: a view's copy may come from another thread than a launch
  std::map<std::string, kernel_info> kernels_;
  std::map<std::string, VkPipeline> pipes_;
  uint32_t stack_bytes_ = 0;
  uint32_t wgs_bytes_ = 0;   // per work-group, manifest line L
  uint64_t static_size_ = 0, statics_ = 0;
  std::string static_hex_;
  std::vector<std::pair<uint64_t, uint64_t>> relocs_;
};

// ---- the backend functions declared in sycl.hpp
inline unsigned long backend_dev_offset(buffer_state &s) {
  if (s.dev == 0) {
    s.dev = vk_rt::get().alloc(s.bytes ? s.bytes : 4);
    s.dev_valid = false;
  }
  return s.dev;
}
inline void backend_sync_to_host(buffer_state &s) { vk_rt::get().sync_down(&s); }
inline void backend_release(buffer_state &s) {
  if (s.dev) { vk_rt::get().release(s.dev); s.dev = 0; }
}
inline void backend_dispatch(const char *key, const void *closure, unsigned closure_bytes, const unsigned *g, const unsigned *l,
                             unsigned lmem, buffer_use *uses, int nuses) {
  buffer_state *bufs[16];
  int modes[16];
  int n = 0;
  for (int i = 0; i < nuses && n < 16; i++) {
    buffer_state *s = uses[i].st;
    if (s->dev == 0) backend_dev_offset(*s);
    bufs[n] = s;
    modes[n] = (reads(uses[i].mode) ? 1 : 0) | (writes(uses[i].mode) ? 2 : 0);
    n++;
  }
  vk_rt::get().dispatch(key, closure, closure_bytes, g, l, lmem, bufs, n, modes);
}
inline void backend_wait() {}
// Data for kernels that the host only copies to and from: in device memory, or else USM in the heap. The pointer is what a
// kernel captures; the host must not follow it.
inline void *backend_device_alloc(unsigned long bytes) {
  vk_rt &r = vk_rt::get();
  if (const uint64_t a = r.device_alloc(bytes)) return reinterpret_cast<void *>((uintptr_t)a);
  return (void *)r.at(r.alloc(bytes ? bytes : 1));
}
inline void backend_device_free(void *p) {
  vk_rt &r = vk_rt::get();
  if (r.in_heap(p)) r.release(r.dev_of(p));
  else r.device_free((uint64_t)(uintptr_t)p);
}
inline void backend_device_write(void *to, const void *from, unsigned long n) {
  vk_rt &r = vk_rt::get();
  if (r.in_heap(to)) std::memcpy(to, from, n);
  else r.device_upload((uint64_t)(uintptr_t)to, from, n);
}
// a write that the next launch may carry: what only that kernel reads
inline void backend_device_write_at_launch(void *to, const void *from, unsigned long n) {
  vk_rt &r = vk_rt::get();
  if (r.in_heap(to)) std::memcpy(to, from, n);
  else if (n <= 65536) r.update_at_launch((uint64_t)(uintptr_t)to, from, n);
  else r.device_upload((uint64_t)(uintptr_t)to, from, n);
}
inline void backend_device_read(void *to, const void *from, unsigned long n) {
  vk_rt &r = vk_rt::get();
  if (r.in_heap(from)) std::memcpy(to, from, n);
  else r.device_download((uint64_t)(uintptr_t)from, to, n);
}
// A USM pointer is the host address of its allocation; a kernel gets the device address (translated on load, see the emitter).
inline void *backend_usm_alloc(unsigned long bytes, unsigned align, int kind) {
  (void)kind;
  vk_rt &r = vk_rt::get();
  return (void *)r.at(r.alloc(bytes, align));
}
inline void backend_usm_free(void *p) {
  vk_rt &r = vk_rt::get();
  if (r.in_heap(p)) r.release(r.dev_of(p));
}
inline void backend_memcpy(void *dst, const void *src, unsigned long n) { std::memmove(dst, src, n); }
inline void backend_memset(void *p, int v, unsigned long n) { std::memset(p, v, n); }
inline bool backend_is_usm(const void *p) { return vk_rt::get().in_heap(p); }

}  // namespace detail
}  // namespace sycl

#endif
