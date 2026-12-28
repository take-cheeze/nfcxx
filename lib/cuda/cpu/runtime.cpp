// The CUDA runtime API on processors that are not GPUs (NFCXX_CUDA_TARGET=cpu and hexagon, docs/notes/cuda-cpu.md):
// build/libnfcxx_cudart_cpu.so. The API and its types are lib/vulkan/cuda_runtime.h's, so a host file built for one of the two
// runtimes links with the other.
//
// An image (the device code of one .cu file, embedded as a cubin is) is "NFCXXCK1", the length of a text as 8 bytes, the text
// ("arch NAME", a line) and a shared object that tools/pathb-c-emit's C was compiled to. An image for this processor is loaded
// here; its kernels run on the threads of this process and device memory is the host's.
//
// Everything is done when its call returns: a launch runs its blocks on the workers and waits for them.
#include "../../vulkan/cuda_runtime.h"

#include <dlfcn.h>
#include <sys/mman.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "nfcxx_kernel.h"

struct nfcxx_vk_stream { int unused; };
struct nfcxx_vk_event { int unused; };
struct nfcxx_vk_library;
struct nfcxx_vk_kernel {
  std::string name;
  const nfc_kernel *k = nullptr;
  nfcxx_vk_library *lib = nullptr;
};
struct nfcxx_vk_library {
  void *handle = nullptr;
  const nfc_module *mod = nullptr;
  std::map<std::string, std::unique_ptr<nfcxx_vk_kernel>> kernels;
};
namespace {
struct Launch {
  nfcxx_vk_kernel *kernel = nullptr;
  dim3 grid, block;
  uint32_t smem = 0;
  std::vector<unsigned char> args;
};
}  // namespace
struct nfcxx_vk_node { Launch launch; };
struct nfcxx_vk_graph { std::vector<std::unique_ptr<nfcxx_vk_node>> nodes; };
struct nfcxx_vk_exec {
  std::vector<Launch> launches;
  std::map<nfcxx_vk_node *, size_t> index;
};

namespace {

std::recursive_mutex g_lock;
using Lock = std::lock_guard<std::recursive_mutex>;
cudaError_t g_last = cudaSuccess;
std::atomic<bool> g_ended{false};
cudaError_t fail(cudaError_t e) {
  if (e != cudaSuccess) { Lock g(g_lock); g_last = e; }
  return e;
}

// The workers: each takes runs of blocks of the launch until none is left.
struct Pool {
  std::vector<std::thread> threads;
  std::mutex m;
  std::condition_variable start, done;
  std::function<void(unsigned)> job;
  uint64_t gen = 0;
  unsigned running = 0;
  bool stop = false;
  explicit Pool(unsigned n) {
    for (unsigned i = 1; i < n; i++)
      threads.emplace_back([this, i] {
        uint64_t seen = 0;
        for (;;) {
          std::unique_lock<std::mutex> l(m);
          start.wait(l, [&] { return stop || gen != seen; });
          if (stop) return;
          seen = gen;
          l.unlock();
          job(i);
          l.lock();
          if (--running == 0) done.notify_all();
        }
      });
  }
  ~Pool() {
    { std::lock_guard<std::mutex> l(m); stop = true; }
    start.notify_all();
    for (auto &t : threads) t.join();
  }
  unsigned size() const { return static_cast<unsigned>(threads.size()) + 1; }
  void run(const std::function<void(unsigned)> &f, unsigned workers) {
    workers = std::min(workers, size());
    if (workers <= 1) { f(0); return; }
    {
      std::lock_guard<std::mutex> l(m);
      job = [&f, workers](unsigned i) { if (i < workers) f(i); };
      running = size() - 1;
      gen++;
    }
    start.notify_all();
    f(0);
    std::unique_lock<std::mutex> l(m);
    done.wait(l, [&] { return running == 0; });
  }
};

struct Ctx {
  std::unique_ptr<Pool> pool;
  std::vector<std::vector<unsigned char>> work;   // a worker's memory for the threads of a block
  std::map<uintptr_t, std::pair<size_t, bool>> buffers;   // address -> (size, of the host)
  size_t used = 0;
  Ctx() {
    const char *e = std::getenv("NFCXX_CPU_THREADS");
    unsigned n = e && *e ? static_cast<unsigned>(std::atoi(e)) : std::thread::hardware_concurrency();
    n = std::max(1u, std::min(n, 256u));
    pool = std::make_unique<Pool>(n);
    work.resize(n);
    std::atexit([] { g_ended = true; });   // as the other runtimes: the device is gone when the program ends
  }
  cudaError_t launch(const Launch &l) {
    nfc_launch nl{};
    nl.k = l.kernel->k;
    nl.grid[0] = l.grid.x; nl.grid[1] = l.grid.y; nl.grid[2] = l.grid.z;
    nl.block[0] = l.block.x; nl.block[1] = l.block.y; nl.block[2] = l.block.z;
    nl.args = l.args.data();
    nl.dyn_shared = l.smem;
    const uint64_t blocks = static_cast<uint64_t>(l.grid.x) * l.grid.y * l.grid.z, threads = static_cast<uint64_t>(l.block.x) * l.block.y * l.block.z;
    if (!blocks || !threads) return cudaErrorInvalidValue;
    if (threads > 1024) return cudaErrorInvalidValue;
    const nfc_module *mod = l.kernel->lib->mod;
    const size_t need = mod->work_size(&nl) + 64;
    const unsigned workers = static_cast<unsigned>(std::min<uint64_t>(pool->size(), blocks));
    const uint64_t step = std::max<uint64_t>(1, blocks / (workers * 8ull));
    std::atomic<uint64_t> next{0};
    std::atomic<int> bad{0};
    pool->run([&](unsigned i) {
      if (work[i].size() < need) work[i].resize(need);
      for (uint64_t b; (b = next.fetch_add(step)) < blocks;)
        if (mod->run_blocks(&nl, b, std::min(blocks, b + step), work[i].data())) bad = 1;
    }, workers);
    return bad ? cudaErrorLaunchFailure : cudaSuccess;
  }
};
Ctx *ctx() {
  static Ctx *c = new Ctx;
  return c;
}

std::map<const void *, nfcxx_vk_kernel *> &named() {
  static std::map<const void *, nfcxx_vk_kernel *> m;
  return m;
}
nfcxx_vk_kernel *kernel_of(const void *func) {
  auto it = named().find(func);
  return it == named().end() ? nullptr : it->second;
}
void pack(Launch &l, void **args) {
  const nfc_kernel *k = l.kernel->k;
  l.args.assign(std::max<size_t>(8, k->args_size), 0);
  for (uint32_t i = 0; i < k->nparams; i++) std::memcpy(l.args.data() + k->params[2 * i], args[i], k->params[2 * i + 1]);
}
cudaError_t allocate(void **p, size_t size, bool host) {
  Lock g(g_lock);
  if (g_ended) return fail(cudaErrorInitializationError);
  void *m = nullptr;
  if (posix_memalign(&m, 4096, std::max<size_t>(size, 1))) return fail(cudaErrorMemoryAllocation);
  ctx()->buffers[reinterpret_cast<uintptr_t>(m)] = {size, host};
  ctx()->used += size;
  *p = m;
  return cudaSuccess;
}
cudaError_t release(void *p) {
  Lock g(g_lock);
  if (g_ended) return fail(cudaErrorInitializationError);
  if (!p) return cudaSuccess;
  auto it = ctx()->buffers.find(reinterpret_cast<uintptr_t>(p));
  if (it == ctx()->buffers.end()) return fail(cudaErrorInvalidValue);
  ctx()->used -= it->second.first;
  ctx()->buffers.erase(it);
  std::free(p);
  return cudaSuccess;
}
#if defined(__x86_64__)
const char *kArch = "x86_64";
#elif defined(__aarch64__)
const char *kArch = "aarch64";
#else
const char *kArch = "unknown";
#endif

}  // namespace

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
    case cudaErrorLaunchFailure: return "cudaErrorLaunchFailure";
    case cudaErrorNotSupported: return "cudaErrorNotSupported";
    default: return "cudaErrorUnknown";
  }
}
const char *cudaGetErrorString(cudaError_t e) {
  switch (e) {
    case cudaSuccess: return "no error";
    case cudaErrorInvalidValue: return "invalid argument";
    case cudaErrorMemoryAllocation: return "out of memory";
    case cudaErrorNoDevice: return "no device";
    case cudaErrorInvalidDevice: return "invalid device ordinal";
    case cudaErrorInvalidKernelImage: return "device kernel image is invalid (it is not for this processor, or it does not load)";
    case cudaErrorInvalidDeviceFunction: return "invalid device function";
    case cudaErrorInvalidSymbol: return "named symbol not found";
    case cudaErrorNotReady: return "device not ready";
    case cudaErrorLaunchFailure: return "a thread of the kernel trapped, or the threads of a block waited for each other without end";
    case cudaErrorNotSupported: return "operation not supported on a processor";
    default: return "unknown error";
  }
}
cudaError_t cudaGetLastError(void) { Lock g(g_lock); const cudaError_t e = g_last; g_last = cudaSuccess; return e; }
cudaError_t cudaPeekAtLastError(void) { Lock g(g_lock); return g_last; }

cudaError_t cudaGetDeviceCount(int *n) { *n = 1; return cudaSuccess; }
cudaError_t cudaGetDevice(int *d) { *d = 0; return cudaSuccess; }
cudaError_t cudaSetDevice(int d) { return d == 0 ? cudaSuccess : fail(cudaErrorInvalidDevice); }
cudaError_t cudaDeviceSynchronize(void) { return cudaSuccess; }
cudaError_t cudaDeviceGetAttribute(int *v, cudaDeviceAttr a, int) {
  Lock g(g_lock);
  if (a == cudaDevAttrMaxThreadsPerBlock) *v = 1024;
  else if (a == cudaDevAttrMultiProcessorCount) *v = static_cast<int>(ctx()->pool->size());
  else return fail(cudaErrorInvalidValue);
  return cudaSuccess;
}
cudaError_t cudaDeviceGetStreamPriorityRange(int *least, int *greatest) { *least = *greatest = 0; return cudaSuccess; }
cudaError_t cudaMemGetInfo(size_t *free_bytes, size_t *total) {
  Lock g(g_lock);
  const size_t all = static_cast<size_t>(sysconf(_SC_PHYS_PAGES)) * static_cast<size_t>(sysconf(_SC_PAGE_SIZE));
  if (total) *total = all;
  if (free_bytes) *free_bytes = all > ctx()->used ? all - ctx()->used : 0;
  return cudaSuccess;
}

cudaError_t cudaMalloc(void **p, size_t size) { return allocate(p, size, false); }
cudaError_t cudaHostAlloc(void **p, size_t size, unsigned int) { return allocate(p, size, true); }
cudaError_t cudaHostGetDevicePointer(void **device, void *host, unsigned int) { *device = host; return cudaSuccess; }
cudaError_t cudaPointerGetAttributes(cudaPointerAttributes *a, const void *p) {
  Lock g(g_lock);
  *a = {};
  auto &b = ctx()->buffers;
  auto it = b.upper_bound(reinterpret_cast<uintptr_t>(p));
  if (it == b.begin()) return cudaSuccess;
  --it;
  if (reinterpret_cast<uintptr_t>(p) >= it->first + std::max<size_t>(1, it->second.first)) return cudaSuccess;
  a->type = it->second.second ? cudaMemoryTypeHost : cudaMemoryTypeDevice;
  a->devicePointer = const_cast<void *>(p);
  a->hostPointer = it->second.second ? const_cast<void *>(p) : nullptr;
  return cudaSuccess;
}
cudaError_t cudaFree(void *p) { return release(p); }
cudaError_t cudaFreeHost(void *p) { return release(p); }
cudaError_t cudaMemcpy(void *dst, const void *src, size_t n, cudaMemcpyKind) { std::memmove(dst, src, n); return cudaSuccess; }
cudaError_t cudaMemcpyAsync(void *dst, const void *src, size_t n, cudaMemcpyKind k, cudaStream_t) { return cudaMemcpy(dst, src, n, k); }
cudaError_t cudaMemset(void *p, int v, size_t n) { std::memset(p, v, n); return cudaSuccess; }
cudaError_t cudaMemsetAsync(void *p, int v, size_t n, cudaStream_t) { return cudaMemset(p, v, n); }

cudaError_t cudaStreamCreateWithFlags(cudaStream_t *s, unsigned int) { *s = new nfcxx_vk_stream{0}; return cudaSuccess; }
cudaError_t cudaStreamCreate(cudaStream_t *s) { return cudaStreamCreateWithFlags(s, 0); }
cudaError_t cudaStreamDestroy(cudaStream_t s) { delete s; return cudaSuccess; }
cudaError_t cudaStreamSynchronize(cudaStream_t) { return cudaSuccess; }
cudaError_t cudaStreamQuery(cudaStream_t) { return cudaSuccess; }
cudaError_t cudaStreamWaitEvent(cudaStream_t, cudaEvent_t, unsigned int) { return cudaSuccess; }

cudaError_t cudaEventCreateWithFlags(cudaEvent_t *e, unsigned int) { *e = new nfcxx_vk_event{0}; return cudaSuccess; }
cudaError_t cudaEventCreate(cudaEvent_t *e) { return cudaEventCreateWithFlags(e, 0); }
cudaError_t cudaEventRecord(cudaEvent_t, cudaStream_t) { return cudaSuccess; }
cudaError_t cudaEventQuery(cudaEvent_t) { return cudaSuccess; }
cudaError_t cudaEventSynchronize(cudaEvent_t) { return cudaSuccess; }
cudaError_t cudaEventElapsedTime(float *, cudaEvent_t, cudaEvent_t) { return fail(cudaErrorNotSupported); }
cudaError_t cudaEventDestroy(cudaEvent_t e) { delete e; return cudaSuccess; }

cudaError_t cudaLibraryLoadData(cudaLibrary_t *out, const void *image, void *, void *, unsigned, void *, void *, unsigned) {
  Lock g(g_lock);
  const char *p = static_cast<const char *>(image);
  if (std::memcmp(p, "NFCXXCK1", 8) != 0) return fail(cudaErrorInvalidKernelImage);
  uint64_t n, size;
  std::memcpy(&n, p + 8, 8);
  std::memcpy(&size, p + 16, 8);
  const std::string text(p + 24, n);
  if (text.rfind(std::string("arch ") + kArch + "\n", 0) != 0) {
    std::fprintf(stderr, "nfcxx: a device image for %s, on %s\n", text.substr(5, text.find('\n') - 5).c_str(), kArch);
    return fail(cudaErrorInvalidKernelImage);
  }
  // the shared object, loaded from memory
  const int fd = memfd_create("nfcxx-kernels", MFD_CLOEXEC);
  if (fd < 0) return fail(cudaErrorInvalidKernelImage);
  const char *code = p + 24 + n;
  for (uint64_t done = 0; done < size;) {
    const ssize_t w = write(fd, code + done, size - done);
    if (w <= 0) { close(fd); return fail(cudaErrorInvalidKernelImage); }
    done += static_cast<uint64_t>(w);
  }
  auto lib = std::make_unique<nfcxx_vk_library>();
  lib->handle = dlopen(("/proc/self/fd/" + std::to_string(fd)).c_str(), RTLD_NOW | RTLD_LOCAL);
  close(fd);
  if (!lib->handle) { std::fprintf(stderr, "nfcxx: %s\n", dlerror()); return fail(cudaErrorInvalidKernelImage); }
  lib->mod = static_cast<const nfc_module *>(dlsym(lib->handle, "nfc_module_table"));
  if (!lib->mod || lib->mod->magic != NFC_MAGIC) return fail(cudaErrorInvalidKernelImage);
  for (uint32_t i = 0; i < lib->mod->nkernels; i++) {
    auto k = std::make_unique<nfcxx_vk_kernel>();
    k->name = lib->mod->kernels[i].name;
    k->k = &lib->mod->kernels[i];
    k->lib = lib.get();
    named()[k.get()] = k.get();
    lib->kernels[k->name] = std::move(k);
  }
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
  for (uint32_t i = 0; i < lib->mod->nvars; i++) {
    if (std::strcmp(lib->mod->vars[i].name, name) != 0) continue;
    if (address) *address = lib->mod->globals + lib->mod->vars[i].off;
    if (bytes) *bytes = lib->mod->vars[i].size;
    return cudaSuccess;
  }
  return fail(cudaErrorInvalidSymbol);
}
cudaError_t cudaLibraryUnload(cudaLibrary_t lib) {
  Lock g(g_lock);
  for (auto it = named().begin(); it != named().end();) it = it->second->lib == lib ? named().erase(it) : std::next(it);
  dlclose(lib->handle);
  delete lib;
  return cudaSuccess;
}

cudaError_t cudaFuncGetAttributes(cudaFuncAttributes *a, const void *func) {
  Lock g(g_lock);
  const auto *k = kernel_of(func);
  if (!k) return fail(cudaErrorInvalidDeviceFunction);
  *a = {};
  a->sharedSizeBytes = k->k->shared_size;
  a->maxThreadsPerBlock = 1024;
  a->maxDynamicSharedSizeBytes = 1 << 20;
  return cudaSuccess;
}
cudaError_t cudaKernelSetAttributeForDevice(cudaKernel_t, cudaFuncAttribute, int, int) { return cudaSuccess; }
cudaError_t cudaOccupancyMaxActiveBlocksPerMultiprocessor(int *blocks, const void *func, int block_size, size_t) {
  Lock g(g_lock);
  if (!kernel_of(func)) return fail(cudaErrorInvalidDeviceFunction);
  if (block_size <= 0) return fail(cudaErrorInvalidValue);
  *blocks = std::max(1, 1024 / block_size);
  return cudaSuccess;
}
cudaError_t cudaLaunchKernelExC(const cudaLaunchConfig_t *cfg, const void *func, void **args) {
  Launch l;
  {
    Lock g(g_lock);
    for (unsigned i = 0; i < cfg->numAttrs; i++)   // the blocks of a launch run one after another on a worker
      if (cfg->attrs[i].id == cudaLaunchAttributeCooperative && cfg->attrs[i].val.cooperative) return fail(cudaErrorNotSupported);
    l.kernel = kernel_of(func);
    if (!l.kernel) return fail(cudaErrorInvalidDeviceFunction);
    l.grid = cfg->gridDim;
    l.block = cfg->blockDim;
    l.smem = static_cast<uint32_t>(cfg->dynamicSmemBytes);
    pack(l, args);
  }
  return fail(ctx()->launch(l));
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
cudaError_t cudaGraphAddKernelNode(cudaGraphNode_t *node, cudaGraph_t g, const cudaGraphNode_t *, size_t, const cudaKernelNodeParams *p) {
  auto made = std::make_unique<nfcxx_vk_node>();
  if (cudaError_t e = node_launch(made->launch, p)) return e;
  g->nodes.push_back(std::move(made));
  *node = g->nodes.back().get();
  return cudaSuccess;
}
cudaError_t cudaGraphKernelNodeSetParams(cudaGraphNode_t node, const cudaKernelNodeParams *p) { return node_launch(node->launch, p); }
cudaError_t cudaGraphKernelNodeSetAttribute(cudaGraphNode_t, cudaKernelNodeAttributeID, const cudaKernelNodeAttrValue *) { return cudaSuccess; }
cudaError_t cudaGraphInstantiate(cudaGraphExec_t *exec, cudaGraph_t g, unsigned int) {
  // a node is added after the ones it names, so the order of the nodes is one of the orders to run them in
  auto x = std::make_unique<nfcxx_vk_exec>();
  for (const auto &n : g->nodes) {
    x->index[n.get()] = x->launches.size();
    x->launches.push_back(n->launch);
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
  for (const Launch &l : exec->launches)
    if (cudaError_t e = ctx()->launch(l)) return fail(e);
  return cudaSuccess;
}
cudaError_t cudaGraphExecDestroy(cudaGraphExec_t exec) { delete exec; return cudaSuccess; }

}  // extern "C"
