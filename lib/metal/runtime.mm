// The CUDA runtime API of lib/vulkan/cuda_runtime.h on Metal (NFCXX_CUDA_TARGET=metal, docs/notes/cuda-metal.md).
//
// A device pointer is the GPU address of a shared buffer. All streams share one queue, and each launch is a command
// buffer of its own, committed at once, so work runs in the order it was given. A kernel's source is compiled when it is
// first launched.
#import <Metal/Metal.h>
#include <dlfcn.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include "../vulkan/cuda_runtime.h"

struct nfcxx_vk_library {
  std::map<std::string, std::unique_ptr<nfcxx_vk_kernel>> kernels;
  std::map<std::string, std::pair<uint64_t, uint64_t>> vars;   // offset in the globals, size
  uint64_t globals = 0;                                         // the device address, or 0
};
struct nfcxx_vk_kernel {
  nfcxx_vk_library *lib = nullptr;
  std::string name, source;
  uint32_t args = 0, shared = 0, flags = 0;                     // flags: 1 uses the warp, 2 dynamic shared memory, 4 arguments in a buffer
  std::vector<std::pair<uint32_t, uint32_t>> params;            // offset, size
  id<MTLLibrary> compiled = nil;
  std::map<std::array<uint32_t, 3>, id<MTLComputePipelineState>> pipelines;   // by the block's size
};
struct nfcxx_vk_stream { int unused; };
struct nfcxx_vk_event { bool recorded = false; std::chrono::steady_clock::time_point time; };
void profile_wait(double);

namespace {

std::recursive_mutex g_lock;
using Lock = std::lock_guard<std::recursive_mutex>;
thread_local cudaError_t g_error = cudaSuccess;
cudaError_t fail(cudaError_t e) {
  if (e != cudaSuccess) g_error = e;
  return e;
}

struct Buffer {
  id<MTLBuffer> buffer;
  size_t size;
  bool host;   // cudaHostAlloc: the program has the buffer's contents
};

struct Ctx {
  id<MTLDevice> device = nil;
  id<MTLCommandQueue> queue = nil;
  id<MTLCommandBuffer> last = nil;
  std::vector<id<MTLCommandBuffer>> pending;
  std::map<uint64_t, Buffer> buffers;   // by device address
  bool lost = false;

  bool sync() {
    const double t0 = pending.empty() ? 0 : std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    for (id<MTLCommandBuffer> cb : pending) {
      [cb waitUntilCompleted];
      if (cb.status == MTLCommandBufferStatusError) {
        std::fprintf(stderr, "nfcxx metal: a launch failed: %s\n", cb.error.localizedDescription.UTF8String);
        lost = true;
      }
    }
    if (t0 != 0) ::profile_wait(std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count() - t0);
    pending.clear();
    return !lost;
  }
  uint64_t create(size_t size, bool host) {
    id<MTLBuffer> b = [device newBufferWithLength:std::max<size_t>(16, size) options:MTLResourceStorageModeShared];
    if (!b) return 0;
    buffers[b.gpuAddress] = Buffer{b, size, host};
    return b.gpuAddress;
  }
  // the buffer that has the device address a, and the place in its contents
  char *contents(const void *a, size_t n) {
    const uint64_t at = reinterpret_cast<uint64_t>(a);
    auto it = buffers.upper_bound(at);
    if (it == buffers.begin()) return nullptr;
    --it;
    const uint64_t off = at - it->first;
    if (off > it->second.size || n > it->second.size - off) return nullptr;
    char *const base = static_cast<char *>(it->second.buffer.contents);   // null for an imported private buffer
    return base ? base + off : nullptr;
  }
};

bool g_ended = false;
// At the program's end: what was launched is waited for, and a later call (of a destructor) is refused.
// NFCXX_METAL_PROFILE=1: at the end, each kernel's launches and the GPU's time in them, and the host's time in launches and waits
struct Profile {
  std::mutex lock;
  std::map<std::string, std::pair<long, double>> kernels;   // launches, GPU seconds
  double launch = 0, wait = 0, declare = 0;
  long waits = 0, buffers = 0, launches = 0;
};
Profile *profile() {
  static Profile *p = std::getenv("NFCXX_METAL_PROFILE") ? new Profile : nullptr;
  return p;
}
}
void profile_wait(double);
namespace {
double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
}
void profile_wait(double t) { if (Profile *p = profile()) { std::lock_guard<std::mutex> g(p->lock); p->wait += t; p->waits++; } }
namespace {
void profile_print() {
  Profile *p = profile();
  if (!p) return;
  std::lock_guard<std::mutex> g(p->lock);
  std::vector<std::pair<double, std::string>> rows;
  double gpu = 0;
  for (auto &k : p->kernels) rows.push_back({k.second.second, k.first}), gpu += k.second.second;
  std::sort(rows.rbegin(), rows.rend());
  std::fprintf(stderr, "nfcxx metal: %ld launches, GPU %.3f s; host: %.3f s in launches (%.3f s declaring %.0f buffers a launch), %.3f s in %ld waits\n",
               p->launches, gpu, p->launch, p->declare, p->launches ? double(p->buffers) / p->launches : 0.0, p->wait, p->waits);
  for (size_t i = 0; i < rows.size() && i < 25; i++)
    std::fprintf(stderr, "  %8.3f s %7ld  %s\n", rows[i].first, p->kernels[rows[i].second].first, rows[i].second.substr(0, 100).c_str());
}
void at_exit();
Ctx *context() {
  static Ctx *c = [] {
    auto *x = new Ctx;
    x->device = MTLCreateSystemDefaultDevice();
    if (x->device) x->queue = [x->device newCommandQueue];
    return x;
  }();
  return c->device && !g_ended ? c : nullptr;
}
}
// lib/metal/nfcxx_metal.h
extern "C" void nfcxxMetalProfile() {
  {
    Lock guard(g_lock);
    if (Ctx *c = context()) c->sync();
  }
  profile_print();
}
namespace {
void at_exit() {
  Lock guard(g_lock);
  if (Ctx *c = context()) c->sync();
  g_ended = true;
  profile_print();
}
#define CTX(c)              \
  Lock guard(g_lock);       \
  Ctx *c = context();       \
  if (!c) return fail(cudaErrorNoDevice)

struct Launch {
  nfcxx_vk_kernel *kernel = nullptr;
  dim3 grid, block;
  uint32_t smem = 0;
  std::vector<char> args;
};

void pack(Launch &l, void **args) {
  l.args.assign(l.kernel->args, 0);
  for (size_t i = 0; i < l.kernel->params.size(); i++)
    std::memcpy(l.args.data() + l.kernel->params[i].first, args[i], l.kernel->params[i].second);
}

id<MTLComputePipelineState> pipeline(Ctx &c, nfcxx_vk_kernel &k, const dim3 &b) {
  const std::array<uint32_t, 3> key{b.x, b.y, b.z};
  if (auto it = k.pipelines.find(key); it != k.pipelines.end()) return it->second;
  NSError *error = nil;
  if (!k.compiled) {
    // NFCXX_METAL_DUMP=DIR: the source of each kernel that is compiled, as DIR/<kernel>.metal
    if (const char *dir = std::getenv("NFCXX_METAL_DUMP")) {
      if (FILE *f = std::fopen((std::string(dir) + "/" + k.name.substr(0, 200) + ".metal").c_str(), "w")) {
        std::fwrite(k.source.data(), 1, k.source.size(), f);
        std::fclose(f);
      }
    }
    // NFCXX_METAL_SOURCE=DIR: DIR/<kernel>.metal, if there is one, in place of the kernel's source (an edited dump, to measure)
    if (const char *dir = std::getenv("NFCXX_METAL_SOURCE")) {
      if (FILE *f = std::fopen((std::string(dir) + "/" + k.name.substr(0, 200) + ".metal").c_str(), "r")) {
        k.source.clear();
        char buf[65536];
        for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) k.source.append(buf, n);
        std::fclose(f);
      }
    }
    MTLCompileOptions *options = [MTLCompileOptions new];
    options.mathMode = MTLMathModeSafe;
    k.compiled = [c.device newLibraryWithSource:@(k.source.c_str()) options:options error:&error];
    if (!k.compiled) {
      std::fprintf(stderr, "nfcxx metal: %s does not compile: %s\n", k.name.c_str(), error.localizedDescription.UTF8String);
      return nil;
    }
  }
  MTLFunctionConstantValues *values = [MTLFunctionConstantValues new];
  [values setConstantValue:&b.x type:MTLDataTypeUInt atIndex:1];
  [values setConstantValue:&b.y type:MTLDataTypeUInt atIndex:2];
  [values setConstantValue:&b.z type:MTLDataTypeUInt atIndex:4];
  id<MTLFunction> f = [k.compiled newFunctionWithName:@"nfc_main" constantValues:values error:&error];
  id<MTLComputePipelineState> p = f ? [c.device newComputePipelineStateWithFunction:f error:&error] : nil;
  if (!p) {
    std::fprintf(stderr, "nfcxx metal: no pipeline for %s: %s\n", k.name.c_str(), error.localizedDescription.UTF8String);
    return nil;
  }
  if ((k.flags & 1) && p.threadExecutionWidth != 32) {
    std::fprintf(stderr, "nfcxx metal: %s uses the warp, and the SIMD group of this pipeline has %lu threads, not 32\n",
                 k.name.c_str(), static_cast<unsigned long>(p.threadExecutionWidth));
    return nil;
  }
  return k.pipelines[key] = p;
}

// NFCXX_METAL_BENCH=KERNEL:N:DIR measures the Nth launch of KERNEL and ends the program: the launch as it is and with each
// DIR/KERNEL*.metal as its source (edited dumps), 7 times each from the same contents of all buffers; the GPU's least and
// median time of each is written. True when it ran.
bool bench(Ctx &c, const Launch &l, size_t shared) {
  static const char *const spec = std::getenv("NFCXX_METAL_BENCH");
  if (!spec) return false;
  nfcxx_vk_kernel &k = *l.kernel;
  const std::string text = spec;
  const size_t c1 = text.find(':'), c2 = text.find(':', c1 + 1);
  if (c1 == std::string::npos || c2 == std::string::npos || text.substr(0, c1) != k.name) return false;
  static long seen = 0;
  if (++seen != std::atol(text.substr(c1 + 1, c2 - c1 - 1).c_str())) return false;
  if (!c.sync()) return false;
  @autoreleasepool {
    std::vector<std::pair<std::string, std::string>> sources{{"as it is", k.source}};
    const std::string dir = text.substr(c2 + 1);
    for (NSString *f in [[[NSFileManager defaultManager] contentsOfDirectoryAtPath:@(dir.c_str()) error:nil] sortedArrayUsingSelector:@selector(compare:)]) {
      const std::string name = f.UTF8String;
      if (name.rfind(k.name.substr(0, 200), 0) != 0 || name.size() < 6 || name.substr(name.size() - 6) != ".metal") continue;
      NSString *body = [NSString stringWithContentsOfFile:@((dir + "/" + name).c_str()) encoding:NSUTF8StringEncoding error:nil];
      if (body) sources.push_back({name.substr(std::min(name.size(), k.name.substr(0, 200).size())), body.UTF8String});
    }
    std::vector<std::vector<char>> saved;
    size_t bytes = 0;
    for (auto &b : c.buffers) {
      const char *at = static_cast<const char *>(b.second.buffer.contents);
      saved.emplace_back(at, at + b.second.buffer.length);
      bytes += b.second.buffer.length;
    }
    std::fprintf(stderr, "nfcxx metal bench: launch %ld of %s, %ux%ux%u blocks of %ux%ux%u threads, %zu buffers of %.0f MB\n", seen,
                 k.name.c_str(), l.grid.x, l.grid.y, l.grid.z, l.block.x, l.block.y, l.block.z, saved.size(), bytes / 1e6);
    std::vector<char> pc(28, 0);
    const uint64_t globals = k.lib->globals;
    std::memcpy(pc.data(), &globals, 8);
    const uint32_t grid[3] = {l.grid.x, l.grid.y, l.grid.z};
    std::memcpy(pc.data() + 16, grid, 12);
    id<MTLBuffer> args = nil;
    if (k.flags & 4) {
      args = [c.device newBufferWithBytes:l.args.data() length:l.args.size() options:MTLResourceStorageModeShared];
      const uint64_t a = args.gpuAddress;
      std::memcpy(pc.data() + 8, &a, 8);
    } else {
      pc.insert(pc.end(), l.args.begin(), l.args.end());
    }
    pc.resize((std::max<size_t>(pc.size(), 32) + 7) / 8 * 8);
    std::vector<id<MTLResource>> all;
    for (auto &b : c.buffers) all.push_back(b.second.buffer);
    if (args) all.push_back(args);
    MTLFunctionConstantValues *values = [MTLFunctionConstantValues new];
    [values setConstantValue:&l.block.x type:MTLDataTypeUInt atIndex:1];
    [values setConstantValue:&l.block.y type:MTLDataTypeUInt atIndex:2];
    [values setConstantValue:&l.block.z type:MTLDataTypeUInt atIndex:4];
    for (auto &source : sources) {
      NSError *error = nil;
      MTLCompileOptions *options = [MTLCompileOptions new];
      options.mathMode = MTLMathModeSafe;
      id<MTLLibrary> lib = [c.device newLibraryWithSource:@(source.second.c_str()) options:options error:&error];
      id<MTLFunction> f = lib ? [lib newFunctionWithName:@"nfc_main" constantValues:values error:&error] : nil;
      id<MTLComputePipelineState> p = f ? [c.device newComputePipelineStateWithFunction:f error:&error] : nil;
      if (!p) {
        std::fprintf(stderr, "  %-28s does not compile: %s\n", source.first.c_str(), error.localizedDescription.UTF8String);
        continue;
      }
      std::vector<double> times;
      for (int run = 0; run < 8; run++) {   // the first run is not counted
        size_t i = 0;
        for (auto &b : c.buffers) std::memcpy(b.second.buffer.contents, saved[i].data(), saved[i].size()), i++;
        id<MTLCommandBuffer> cb = [c.queue commandBuffer];
        id<MTLComputeCommandEncoder> e = [cb computeCommandEncoder];
        [e setComputePipelineState:p];
        [e setBytes:pc.data() length:pc.size() atIndex:0];
        [e setThreadgroupMemoryLength:shared atIndex:0];
        [e useResources:all.data() count:all.size() usage:MTLResourceUsageRead | MTLResourceUsageWrite];
        [e dispatchThreadgroups:MTLSizeMake(l.grid.x, l.grid.y, l.grid.z) threadsPerThreadgroup:MTLSizeMake(l.block.x, l.block.y, l.block.z)];
        [e endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        if (cb.status != MTLCommandBufferStatusCompleted) {
          std::fprintf(stderr, "  %-28s fails: %s\n", source.first.c_str(), cb.error.localizedDescription.UTF8String);
          break;
        }
        if (run) times.push_back(cb.GPUEndTime - cb.GPUStartTime);
      }
      if (times.size() < 7) continue;
      // a sum of the bytes of all buffers after the last run, to tell a source that gives other results
      uint64_t sum = 0;
      for (auto &b : c.buffers) {
        const unsigned char *at = static_cast<const unsigned char *>(b.second.buffer.contents);
        for (size_t j = 0, n = b.second.buffer.length; j < n; j++) sum = sum * 31 + at[j];
      }
      std::sort(times.begin(), times.end());
      std::fprintf(stderr, "  %-28s least %8.3f ms, median %8.3f ms, contents %016llx\n", source.first.c_str(), times[0] * 1e3, times[3] * 1e3,
                   static_cast<unsigned long long>(sum));
    }
  }
  return true;
}

cudaError_t launch(Ctx &c, const Launch &l) {
  nfcxx_vk_kernel &k = *l.kernel;
  if (c.lost) return cudaErrorLaunchFailure;
  if (!l.grid.x || !l.grid.y || !l.grid.z || !l.block.x || !l.block.y || !l.block.z) {
    std::fprintf(stderr, "nfcxx metal: %s is launched with a grid of %ux%ux%u blocks of %ux%ux%u threads\n", k.name.c_str(), l.grid.x,
                 l.grid.y, l.grid.z, l.block.x, l.block.y, l.block.z);
    return cudaErrorInvalidValue;
  }
  const size_t shared = std::max<size_t>(16, ((k.shared + 15) / 16 * 16 + l.smem + 15) / 16 * 16);
  if (shared > c.device.maxThreadgroupMemoryLength) {
    std::fprintf(stderr, "nfcxx metal: %s wants %zu bytes of shared memory, and a threadgroup of this device has %lu\n", k.name.c_str(),
                 shared, static_cast<unsigned long>(c.device.maxThreadgroupMemoryLength));
    return cudaErrorInvalidValue;
  }
  if (bench(c, l, shared)) std::_Exit(0);
  Profile *const prof = profile();
  const double t_launch = prof ? now() : 0;
  @autoreleasepool {
    id<MTLComputePipelineState> p = pipeline(c, k, l.block);
    if (!p) return cudaErrorInvalidKernelImage;
    if (static_cast<size_t>(l.block.x) * l.block.y * l.block.z > p.maxTotalThreadsPerThreadgroup) {
      std::fprintf(stderr, "nfcxx metal: %s is launched with blocks of %ux%ux%u threads, and a threadgroup of this pipeline has %lu\n",
                   k.name.c_str(), l.block.x, l.block.y, l.block.z, static_cast<unsigned long>(p.maxTotalThreadsPerThreadgroup));
      return cudaErrorInvalidValue;
    }

    // struct PC of the source: globals, args, the grid, and the arguments when they are short
    std::vector<char> pc(28, 0);
    const uint64_t globals = k.lib->globals;
    std::memcpy(pc.data(), &globals, 8);
    const uint32_t grid[3] = {l.grid.x, l.grid.y, l.grid.z};
    std::memcpy(pc.data() + 16, grid, 12);
    id<MTLBuffer> args = nil;
    if (k.flags & 4) {
      args = [c.device newBufferWithBytes:l.args.data() length:l.args.size() options:MTLResourceStorageModeShared];
      if (!args) return cudaErrorMemoryAllocation;
      const uint64_t a = args.gpuAddress;
      std::memcpy(pc.data() + 8, &a, 8);
    } else {
      pc.insert(pc.end(), l.args.begin(), l.args.end());
    }
    pc.resize((std::max<size_t>(pc.size(), 32) + 7) / 8 * 8);

    // at the first launch, so that it runs before the destructors of the program's static objects
    static const int registered = std::atexit(at_exit);
    (void)registered;
    id<MTLCommandBuffer> cb = [c.queue commandBuffer];
    id<MTLComputeCommandEncoder> e = [cb computeCommandEncoder];
    [e setComputePipelineState:p];
    [e setBytes:pc.data() length:pc.size() atIndex:0];
    [e setThreadgroupMemoryLength:shared atIndex:0];
    // the kernel reaches memory by addresses, so each buffer is declared as used
    const double t_declare = prof ? now() : 0;
    std::vector<id<MTLResource>> all;
    for (auto &b : c.buffers) all.push_back(b.second.buffer);
    if (args) all.push_back(args);
    if (!all.empty()) [e useResources:all.data() count:all.size() usage:MTLResourceUsageRead | MTLResourceUsageWrite];
    if (prof) {
      std::lock_guard<std::mutex> g(prof->lock);
      prof->declare += now() - t_declare;
      prof->buffers += all.size();
      prof->launches++;
    }
    [e dispatchThreadgroups:MTLSizeMake(l.grid.x, l.grid.y, l.grid.z) threadsPerThreadgroup:MTLSizeMake(l.block.x, l.block.y, l.block.z)];
    [e endEncoding];
    if (prof) {
      const std::string name = k.name;
      [cb addCompletedHandler:^(id<MTLCommandBuffer> done) {
        std::lock_guard<std::mutex> g(prof->lock);
        auto &row = prof->kernels[name];
        row.first++;
        row.second += done.GPUEndTime - done.GPUStartTime;
      }];
    }
    [cb commit];
    c.pending.push_back(cb);
    // NFCXX_METAL_SYNC=1: each launch is waited for, to tell a fault of the order of launches from one within a kernel
    static const bool wait = std::getenv("NFCXX_METAL_SYNC") != nullptr;
    if (wait) [cb waitUntilCompleted];
  }
  if (prof) {
    std::lock_guard<std::mutex> g(prof->lock);
    prof->launch += now() - t_launch;
  }
  if (c.pending.size() > 256 && !c.sync()) return cudaErrorLaunchFailure;
  return cudaSuccess;
}

std::unordered_map<const void *, nfcxx_vk_kernel *> &named() {
  static auto *m = new std::unordered_map<const void *, nfcxx_vk_kernel *>;
  return *m;
}
nfcxx_vk_kernel *kernel_of(const void *func) {
  auto it = named().find(func);
  return it == named().end() ? nullptr : it->second;
}

cudaError_t copy(Ctx &c, void *dst, const void *src, size_t n, cudaMemcpyKind kind) {
  if (!n) return cudaSuccess;
  if (!c.sync()) return cudaErrorLaunchFailure;
  bool from_device = kind == cudaMemcpyDeviceToHost || kind == cudaMemcpyDeviceToDevice;
  bool to_device = kind == cudaMemcpyHostToDevice || kind == cudaMemcpyDeviceToDevice;
  if (kind == cudaMemcpyDefault) from_device = c.contents(src, n), to_device = c.contents(dst, n);
  char *d = to_device ? c.contents(dst, n) : static_cast<char *>(dst);
  const char *s = from_device ? c.contents(src, n) : static_cast<const char *>(src);
  if (!d || !s) return cudaErrorInvalidValue;
  std::memmove(d, s, n);
  return cudaSuccess;
}

}  // namespace

struct nfcxx_vk_node { Launch launch; std::vector<nfcxx_vk_node *> deps; };
struct nfcxx_vk_graph { std::vector<std::unique_ptr<nfcxx_vk_node>> nodes; };
struct nfcxx_vk_exec {
  std::vector<Launch> launches;   // in the order the nodes were added, which has each after the ones it names
  std::unordered_map<nfcxx_vk_node *, size_t> index;
};

const char *cudaGetErrorName(cudaError_t e) {
  switch (e) {
#define N(x) case x: return #x;
    N(cudaSuccess) N(cudaErrorInvalidValue) N(cudaErrorMemoryAllocation) N(cudaErrorInitializationError)
    N(cudaErrorInvalidDeviceFunction) N(cudaErrorNoDevice) N(cudaErrorInvalidDevice) N(cudaErrorInvalidKernelImage)
    N(cudaErrorInvalidResourceHandle) N(cudaErrorInvalidSymbol) N(cudaErrorNotReady) N(cudaErrorLaunchFailure)
    N(cudaErrorCooperativeLaunchTooLarge) N(cudaErrorNotSupported) N(cudaErrorUnknown)
#undef N
  }
  return "cudaErrorUnknown";
}
const char *cudaGetErrorString(cudaError_t e) { return e == cudaSuccess ? "no error" : cudaGetErrorName(e); }
cudaError_t cudaGetLastError(void) { const cudaError_t e = g_error; g_error = cudaSuccess; return e; }
cudaError_t cudaPeekAtLastError(void) { return g_error; }
cudaError_t cudaGetDeviceCount(int *n) { *n = context() ? 1 : 0; return *n ? cudaSuccess : fail(cudaErrorNoDevice); }
cudaError_t cudaGetDevice(int *d) { *d = 0; return cudaSuccess; }
cudaError_t cudaSetDevice(int d) { return d == 0 ? cudaSuccess : fail(cudaErrorInvalidDevice); }
cudaError_t cudaDeviceSynchronize(void) { CTX(c); return c->sync() ? cudaSuccess : fail(cudaErrorLaunchFailure); }
cudaError_t cudaDeviceGetAttribute(int *v, cudaDeviceAttr a, int) {
  // Metal does not say how many threadgroups run at once. A program that launches as many blocks as fit the device (the
  // multiprocessors times the occupancy) and has them claim work stopped gaining at 32 on an M4; NFCXX_METAL_SMS is another.
  static const int sms = [] {
    const char *e = std::getenv("NFCXX_METAL_SMS");
    const int n = e ? std::atoi(e) : 0;
    return n > 0 ? n : 32;
  }();
  *v = a == cudaDevAttrMaxThreadsPerBlock ? 1024 : a == cudaDevAttrMultiProcessorCount ? sms : 1;
  return cudaSuccess;
}
cudaError_t cudaDeviceGetStreamPriorityRange(int *lo, int *hi) { *lo = *hi = 0; return cudaSuccess; }
cudaError_t cudaMemGetInfo(size_t *free_bytes, size_t *total) {
  CTX(c);
  const size_t t = c->device.recommendedMaxWorkingSetSize, used = c->device.currentAllocatedSize;
  if (total) *total = t;
  if (free_bytes) *free_bytes = t > used ? t - used : 0;
  return cudaSuccess;
}
cudaError_t cudaMalloc(void **p, size_t n) {
  CTX(c);
  *p = nullptr;
  if (!n) return cudaSuccess;
  const uint64_t a = c->create(n, false);
  if (!a) return fail(cudaErrorMemoryAllocation);
  *p = reinterpret_cast<void *>(a);
  return cudaSuccess;
}
// lib/metal/nfcxx_metal.h: a buffer of the program's own (a PyTorch MPS tensor's) is made one that kernels may use. It is
// held until cudaFree of the address.
extern "C" void *nfcxxMetalImportBuffer(void *mtl_buffer) {
  Lock guard(g_lock);
  Ctx *c = context();
  if (!c) {
    fail(cudaErrorNoDevice);
    return nullptr;
  }
  id<MTLBuffer> b = (__bridge id<MTLBuffer>)mtl_buffer;
  if (!b || b.device != c->device) {
    fail(cudaErrorInvalidValue);
    return nullptr;
  }
  c->buffers[b.gpuAddress] = Buffer{b, b.length, false};
  return reinterpret_cast<void *>(b.gpuAddress);
}
cudaError_t cudaFree(void *p) {
  CTX(c);
  if (!p) return cudaSuccess;
  if (!c->sync()) return fail(cudaErrorLaunchFailure);
  return c->buffers.erase(reinterpret_cast<uint64_t>(p)) ? cudaSuccess : fail(cudaErrorInvalidValue);
}
cudaError_t cudaHostAlloc(void **p, size_t n, unsigned int) {
  CTX(c);
  const uint64_t a = c->create(n, true);
  if (!a) return fail(cudaErrorMemoryAllocation);
  *p = c->buffers[a].buffer.contents;
  return cudaSuccess;
}
static std::pair<const uint64_t, Buffer> *host_buffer(Ctx &c, const void *host) {
  for (auto &b : c.buffers) {
    const char *base = static_cast<const char *>(b.second.buffer.contents);
    if (b.second.host && host >= base && host < base + b.second.size) return &b;
  }
  return nullptr;
}
cudaError_t cudaHostGetDevicePointer(void **device, void *host, unsigned int) {
  CTX(c);
  auto *b = host_buffer(*c, host);
  if (!b) return fail(cudaErrorInvalidValue);
  *device = reinterpret_cast<void *>(b->first + (static_cast<char *>(host) - static_cast<char *>(b->second.buffer.contents)));
  return cudaSuccess;
}
cudaError_t cudaFreeHost(void *p) {
  CTX(c);
  if (!p) return cudaSuccess;
  auto *b = host_buffer(*c, p);
  if (!b || b->second.buffer.contents != p) return fail(cudaErrorInvalidValue);
  if (!c->sync()) return fail(cudaErrorLaunchFailure);
  c->buffers.erase(b->first);
  return cudaSuccess;
}
cudaError_t cudaPointerGetAttributes(cudaPointerAttributes *a, const void *p) {
  CTX(c);
  *a = {};
  if (auto *h = host_buffer(*c, p)) {
    a->type = cudaMemoryTypeHost;
    a->hostPointer = const_cast<void *>(p);
    a->devicePointer = reinterpret_cast<void *>(h->first + (static_cast<const char *>(p) - static_cast<const char *>(h->second.buffer.contents)));
  } else if (char *at = c->contents(p, 1)) {
    a->type = cudaMemoryTypeDevice;
    a->devicePointer = const_cast<void *>(p);
    auto it = --c->buffers.upper_bound(reinterpret_cast<uint64_t>(p));
    if (it->second.host) a->type = cudaMemoryTypeHost, a->hostPointer = at;
  }
  return cudaSuccess;
}
cudaError_t cudaMemcpy(void *d, const void *s, size_t n, cudaMemcpyKind kind) { CTX(c); return fail(copy(*c, d, s, n, kind)); }
cudaError_t cudaMemset(void *p, int v, size_t n) {
  CTX(c);
  if (!n) return cudaSuccess;
  if (!c->sync()) return fail(cudaErrorLaunchFailure);
  char *d = c->contents(p, n);
  if (!d) return fail(cudaErrorInvalidValue);
  std::memset(d, v, n);
  return cudaSuccess;
}
extern "C" cudaError_t cudaMemcpyAsync(void *d, const void *s, size_t n, cudaMemcpyKind kind, cudaStream_t) { return cudaMemcpy(d, s, n, kind); }
extern "C" cudaError_t cudaMemsetAsync(void *p, int v, size_t n, cudaStream_t) { return cudaMemset(p, v, n); }

cudaError_t cudaStreamCreate(cudaStream_t *s) { *s = new nfcxx_vk_stream{0}; return cudaSuccess; }
cudaError_t cudaStreamCreateWithFlags(cudaStream_t *s, unsigned int) { return cudaStreamCreate(s); }
cudaError_t cudaStreamDestroy(cudaStream_t s) { delete s; return cudaSuccess; }
cudaError_t cudaStreamSynchronize(cudaStream_t) { return cudaDeviceSynchronize(); }
cudaError_t cudaStreamQuery(cudaStream_t) {
  CTX(c);
  for (id<MTLCommandBuffer> cb : c->pending)
    if (cb.status < MTLCommandBufferStatusCompleted) return cudaErrorNotReady;
  return c->sync() ? cudaSuccess : fail(cudaErrorLaunchFailure);
}
cudaError_t cudaStreamWaitEvent(cudaStream_t, cudaEvent_t, unsigned int) { return cudaSuccess; }
cudaError_t cudaEventCreate(cudaEvent_t *e) { *e = new nfcxx_vk_event; return cudaSuccess; }
cudaError_t cudaEventCreateWithFlags(cudaEvent_t *e, unsigned int) { return cudaEventCreate(e); }
// An event is recorded when the device has done what came before it: recording waits.
cudaError_t cudaEventRecord(cudaEvent_t e, cudaStream_t) {
  CTX(c);
  if (!c->sync()) return fail(cudaErrorLaunchFailure);
  e->recorded = true;
  e->time = std::chrono::steady_clock::now();
  return cudaSuccess;
}
cudaError_t cudaEventQuery(cudaEvent_t) { return cudaSuccess; }
cudaError_t cudaEventSynchronize(cudaEvent_t) { return cudaSuccess; }
cudaError_t cudaEventElapsedTime(float *ms, cudaEvent_t a, cudaEvent_t b) {
  if (!a->recorded || !b->recorded) return fail(cudaErrorInvalidResourceHandle);
  *ms = std::chrono::duration<float, std::milli>(b->time - a->time).count();
  return cudaSuccess;
}
cudaError_t cudaEventDestroy(cudaEvent_t e) { delete e; return cudaSuccess; }

cudaError_t cudaLibraryLoadData(cudaLibrary_t *out, const void *image, void *, void *, unsigned, void *, void *, unsigned) {
  CTX(c);
  const char *p = static_cast<const char *>(image);
  if (std::memcmp(p, "NFCXXMT1", 8) != 0) return fail(cudaErrorInvalidKernelImage);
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
      k->source.assign(code + off, size);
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
      if (!size) continue;
      lib->globals = c->create(size, false);
      if (!lib->globals) return fail(cudaErrorMemoryAllocation);
      char *to = static_cast<char *>(c->buffers[lib->globals].buffer.contents);
      for (uint64_t i = 0; i < size; i++) to[i] = static_cast<char>(std::stoi(hex.substr(2 * i, 2), nullptr, 16));
    }
  }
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
  if (address) *address = reinterpret_cast<void *>(lib->globals + it->second.first);
  if (bytes) *bytes = it->second.second;
  return cudaSuccess;
}
cudaError_t cudaLibraryUnload(cudaLibrary_t lib) {
  CTX(c);
  if (!c->sync()) return fail(cudaErrorLaunchFailure);
  for (auto it = named().begin(); it != named().end();) it = it->second->lib == lib ? named().erase(it) : std::next(it);
  if (lib->globals) c->buffers.erase(lib->globals);
  delete lib;
  return cudaSuccess;
}

cudaError_t cudaFuncGetAttributes(cudaFuncAttributes *a, const void *func) {
  CTX(c);
  const auto *k = kernel_of(func);
  if (!k) return fail(cudaErrorInvalidDeviceFunction);
  *a = {};
  a->sharedSizeBytes = k->shared;
  a->maxThreadsPerBlock = 1024;
  a->maxDynamicSharedSizeBytes = static_cast<int>(c->device.maxThreadgroupMemoryLength - k->shared);
  return cudaSuccess;
}
cudaError_t cudaKernelSetAttributeForDevice(cudaKernel_t, cudaFuncAttribute, int, int) { return cudaSuccess; }
cudaError_t cudaOccupancyMaxActiveBlocksPerMultiprocessor(int *blocks, const void *func, int block_size, size_t smem) {
  CTX(c);
  const auto *k = kernel_of(func);
  if (!k || block_size <= 0) return fail(cudaErrorInvalidValue);
  *blocks = std::max(1, 1024 / block_size);
  if (const size_t s = k->shared + smem)
    *blocks = std::max(1, std::min<int>(*blocks, static_cast<int>(c->device.maxThreadgroupMemoryLength / s)));
  return cudaSuccess;
}
cudaError_t cudaLaunchKernelExC(const cudaLaunchConfig_t *cfg, const void *func, void **args) {
  CTX(c);
  for (unsigned i = 0; i < cfg->numAttrs; i++)   // Metal does not promise that all blocks run at once
    if (cfg->attrs[i].id == cudaLaunchAttributeCooperative && cfg->attrs[i].val.cooperative) return fail(cudaErrorNotSupported);
  Launch l;
  l.kernel = kernel_of(func);
  if (!l.kernel) return fail(cudaErrorInvalidDeviceFunction);
  l.grid = cfg->gridDim;
  l.block = cfg->blockDim;
  l.smem = static_cast<uint32_t>(cfg->dynamicSmemBytes);
  pack(l, args);
  return fail(launch(*c, l));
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
  auto x = std::make_unique<nfcxx_vk_exec>();
  for (const auto &n : g->nodes) {
    for (nfcxx_vk_node *p : n->deps)
      if (!x->index.count(p)) return fail(cudaErrorInvalidValue);
    x->index[n.get()] = x->launches.size();
    x->launches.push_back(n->launch);
  }
  *exec = x.release();
  return cudaSuccess;
}
cudaError_t cudaGraphExecKernelNodeSetParams(cudaGraphExec_t x, cudaGraphNode_t node, const cudaKernelNodeParams *p) {
  auto it = x->index.find(node);
  if (it == x->index.end()) return fail(cudaErrorInvalidValue);
  return node_launch(x->launches[it->second], p);
}
cudaError_t cudaGraphLaunch(cudaGraphExec_t x, cudaStream_t) {
  CTX(c);
  for (const Launch &l : x->launches)
    if (cudaError_t e = launch(*c, l)) return fail(e);
  return cudaSuccess;
}
cudaError_t cudaGraphExecDestroy(cudaGraphExec_t x) { delete x; return cudaSuccess; }
