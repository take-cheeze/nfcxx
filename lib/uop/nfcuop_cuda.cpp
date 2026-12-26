// nfcuop CUDA runtime: CudaModule compiles render_cuda's .cu file into a shared library and drives it through libcudart. The
// renderer is in nfcuop_cgen.cpp, next to render_opencl's. See nfcuop_cuda.hpp.
#include "nfcuop_cuda.hpp"

#include <dlfcn.h>
#include <stdlib.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>

#include "nfcuop_raw.hpp"

namespace nfcuop {

namespace {

std::string env_or(const char* name, const std::string& fallback) {
  const char* e = std::getenv(name);
  return e && *e ? e : fallback;
}

std::string slurp(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  std::ostringstream s;
  s << f.rdbuf();
  return s.str();
}

std::string quoted(const std::string& s) {
  std::string out = "'";
  for (char c : s) out += c == '\'' ? std::string("'\\''") : std::string(1, c);
  return out + "'";
}

// The directory of libcudart.so under cuda_home ("" when there is none: the linker's own paths are used).
std::string cudart_dir(const std::string& home) {
  for (const char* d : {"/lib64", "/lib", "/targets/x86_64-linux/lib", "/targets/sbsa-linux/lib"})
    if (access((home + d + "/libcudart.so").c_str(), R_OK) == 0) return home + d;
  return "";
}

// Appended to the program: the runtime API calls the module makes, so that the library itself needs neither CUDA's headers nor
// a dlopen of libcudart.
const char* const kHost = R"(
extern "C" int nfcuop_cuda_malloc(void** p, size_t bytes) { return (int)cudaMalloc(p, bytes); }
extern "C" int nfcuop_cuda_free(void* p) { return (int)cudaFree(p); }
extern "C" int nfcuop_cuda_write(void* dst, const void* src, size_t bytes) { return (int)cudaMemcpy(dst, src, bytes, cudaMemcpyHostToDevice); }
extern "C" int nfcuop_cuda_read(void* dst, const void* src, size_t bytes) { return (int)cudaMemcpy(dst, src, bytes, cudaMemcpyDeviceToHost); }
extern "C" int nfcuop_cuda_copy(void* dst, const void* src, size_t bytes, void* stream) {
  return (int)cudaMemcpyAsync(dst, src, bytes, cudaMemcpyDeviceToDevice, (cudaStream_t)stream);
}
extern "C" int nfcuop_cuda_sync(void) { return (int)cudaDeviceSynchronize(); }
extern "C" const char* nfcuop_cuda_error(int e) { return cudaGetErrorString((cudaError_t)e); }
)";

}  // namespace

CudaToolchain CudaToolchain::from_env() {
  CudaToolchain t;
  t.vulkan = env_or("NFCXX_CUDA_TARGET", "") == "vulkan";
  t.root = env_or("NFCXX_ROOT", ".");
  if (char* full = realpath(t.root.c_str(), nullptr)) {   // the module finds the Vulkan runtime by it, from any directory
    t.root = full;
    std::free(full);
  }
  t.cc = env_or("NFCUOP_CUDA_CC", t.root + (t.vulkan ? "/nfcxx" : "/scripts/nfcxx-cuda"));
  t.cuda_home = env_or("CUDA_HOME", "/usr/local/cuda");
  t.arch = t.vulkan ? "vulkan" : env_or("NFCUOP_CUDA_ARCH", "");
  return t;
}

bool cuda_available(std::string* why, std::string* arch) {
  auto no = [&](const std::string& s) {
    if (why) *why = s;
    return false;
  };
  const CudaToolchain tc = CudaToolchain::from_env();
  if (tc.vulkan) {
    const std::string so = tc.root + "/build/libnfcxx_cudart_vk.so";
    void* rt = dlopen(so.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!rt) return no(std::string("the CUDA runtime on Vulkan is not built (ninja -C lib/vulkan): ") + dlerror());
    auto devices = reinterpret_cast<int (*)(int*)>(dlsym(rt, "cudaGetDeviceCount"));
    int n = 0;
    if (!devices || devices(&n) || n == 0) return no("no Vulkan device for the CUDA runtime");
    if (arch) *arch = "vulkan";
    return true;
  }
  void* lib = dlopen("libcuda.so.1", RTLD_NOW | RTLD_LOCAL);   // never closed: the driver keeps threads
  if (!lib) return no(std::string("cannot open libcuda.so.1: ") + dlerror());
  auto init = reinterpret_cast<int (*)(unsigned)>(dlsym(lib, "cuInit"));
  auto count = reinterpret_cast<int (*)(int*)>(dlsym(lib, "cuDeviceGetCount"));
  auto get = reinterpret_cast<int (*)(int*, int)>(dlsym(lib, "cuDeviceGet"));
  auto attr = reinterpret_cast<int (*)(int*, int, int)>(dlsym(lib, "cuDeviceGetAttribute"));
  if (!init || !count || !get || !attr) return no("libcuda.so.1 lacks the driver API");
  int n = 0, dev = 0, major = 0, minor = 0;
  if (const int rc = init(0)) return no("cuInit failed (error " + std::to_string(rc) + ")");
  if (count(&n) || n == 0 || get(&dev, 0)) return no("no CUDA GPU");
  if (attr(&major, 75, dev) || attr(&minor, 76, dev)) return no("the GPU's compute capability is unknown");   // CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_*
  if (arch) *arch = "sm_" + std::to_string(major) + std::to_string(minor);
  return true;
}

struct CudaModule::Impl {
  void* lib = nullptr;
  int (*kernel)(int, void* const*, void*) = nullptr;
  int (*malloc)(void**, size_t) = nullptr;
  int (*free)(void*) = nullptr;
  int (*write)(void*, const void*, size_t) = nullptr;
  int (*read)(void*, const void*, size_t) = nullptr;
  int (*copy)(void*, const void*, size_t, void*) = nullptr;
  int (*sync)() = nullptr;
  const char* (*error)(int) = nullptr;
  void* arena = nullptr;
  std::vector<void*> own;      // run()'s input and output buffers
  std::vector<size_t> bytes;   // of each input and output
  void check(int rc, const std::string& what) const {
    if (rc) throw Error("CudaModule: " + what + " failed: " + error(rc));
  }
  void* alloc(size_t n) const {
    void* p = nullptr;
    check(malloc(&p, std::max<size_t>(n, 16)), "allocating " + std::to_string(n) + " bytes on the GPU");
    return p;
  }
  ~Impl() {   // the library stays loaded: its kernels are registered with the runtime until the process ends
    if (!lib || !free) return;
    for (void* p : own) free(p);
    if (arena) free(arena);
  }
};

CudaModule::CudaModule() : impl_(new Impl()) {}
CudaModule::~CudaModule() = default;

void* CudaModule::alloc(size_t bytes) { return impl_->alloc(bytes); }
void CudaModule::free(void* p) { impl_->check(impl_->free(p), "freeing a buffer"); }
void CudaModule::write(void* device, const void* host, size_t bytes) { impl_->check(impl_->write(device, host, bytes), "writing a buffer"); }
void CudaModule::read(void* host, const void* device, size_t bytes) { impl_->check(impl_->read(host, device, bytes), "reading a buffer"); }
void CudaModule::copy(void* to, const void* from, size_t bytes, void* stream) { impl_->check(impl_->copy(to, from, bytes, stream), "copying a buffer"); }
void CudaModule::sync() { impl_->check(impl_->sync(), "the program"); }

std::shared_ptr<CudaModule> CudaModule::compile(const CudaProgram& p, const CudaToolchain& tc) {
  std::string arch = tc.arch, why;
  if (arch.empty() && !cuda_available(&why, &arch)) throw Error("CudaModule: " + why);
  // $NFCUOP_CUDA_CACHE: a directory of compiled programs. A file's name is a hash, so its .key has what was compiled, and how
  const std::string flags = tc.fast ? " -use_fast_math" : " -fmad=false", cache = env_or("NFCUOP_CUDA_CACHE", "");
  const std::string key = tc.cc + "\n" + (tc.vulkan ? tc.root : tc.cuda_home) + "\n" + arch + flags + "\n" + p.source + kHost;
  uint64_t h = 14695981039346656037ull;
  for (unsigned char c : key) h = (h ^ c) * 1099511628211ull;
  char hex[20];
  std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(h));
  const std::string kept = cache + "/" + hex + ".so", kept_key = cache + "/" + hex + ".key";
  if (!cache.empty() && access(kept.c_str(), R_OK) == 0 && slurp(kept_key) == key) return load(p, kept, tc.vulkan, nullptr);
  std::string tmpl = env_or("TMPDIR", "/tmp") + "/nfcuop-XXXXXX";
  if (!mkdtemp(&tmpl[0])) throw Error("CudaModule: cannot create a temporary directory");
  const std::string d = tmpl, cu = d + "/prog.cu", o = d + "/prog.o", so = d + "/prog.so", log = d + "/log.txt";
  { std::ofstream f(cu); f << p.source << kHost; }
  const std::string dir = tc.vulkan ? tc.root + "/build" : cudart_dir(tc.cuda_home);
  const std::string compile = tc.vulkan ? std::string("env -u CUDA_HOME NFCXX_CUDA_TARGET=vulkan ") + (tc.fast ? "NFCXX_CUDA_FAST_MATH=1 " : "NFCXX_CUDA_FMAD=0 ") + tc.cc +
                                              " -std=c++17 -O2 -fPIC -I" + quoted(tc.root + "/lib/vulkan") + " -I" + quoted(tc.root + "/lib/cuda/host")
                                        : "CUDA_HOME=" + quoted(tc.cuda_home) + " " + tc.cc + flags + " -arch=" + arch + " -Xcompiler -fPIC";
  const std::string cmd = "{ " + compile + " -c " + quoted(cu) + " -o " + quoted(o) +
                          " && c++ -shared -o " + quoted(so) + " " + quoted(o) + (dir.empty() ? "" : " -L" + quoted(dir) + " -Wl,-rpath," + quoted(dir)) +
                          (tc.vulkan ? " -lnfcxx_cudart_vk" : " -lcudart") + "; } > " + quoted(log) + " 2>&1";
  const int rc = std::system(cmd.c_str());
  const std::string output = slurp(log);
  std::string err;
  std::shared_ptr<CudaModule> m;
  if (rc == 0) m = load(p, so, tc.vulkan, &err);
  if (m && !cache.empty()) {   // the key last, each by a rename: another process sees all of a file or none
    const std::string part = kept + "." + d.substr(d.size() - 6);
    { std::ofstream f(part, std::ios::binary); f << slurp(so); }
    { std::ofstream f(part + "k", std::ios::binary); f << key; }
    if (std::rename(part.c_str(), kept.c_str()) || std::rename((part + "k").c_str(), kept_key.c_str())) { unlink(part.c_str()); unlink((part + "k").c_str()); }
  }
  for (const std::string& f : {cu, o, so, log}) unlink(f.c_str());
  rmdir(d.c_str());
  if (rc != 0) throw Error("CudaModule: compiling the generated CUDA failed (" + tc.cc + "):\n" + output);
  if (!m) throw Error("CudaModule: dlopen failed: " + err);
  return m;
}

// The module of a compiled library. Throws when it cannot be opened, or with `err` says why and returns nullptr.
std::shared_ptr<CudaModule> CudaModule::load(const CudaProgram& p, const std::string& so, bool vulkan, std::string* err) {
  std::shared_ptr<CudaModule> m(new CudaModule());
  Impl& I = *m->impl_;
  // The Vulkan runtime has the names of libcudart, which the process may have loaded for all (PyTorch does): the module's own first
  if (!(I.lib = dlopen(so.c_str(), RTLD_NOW | RTLD_LOCAL | (vulkan ? RTLD_DEEPBIND : 0)))) {
    const std::string why = dlerror();
    if (!err) throw Error("CudaModule: dlopen failed: " + why);
    *err = why;
    return nullptr;
  }
  auto sym = [&](const char* name, auto** fp) {
    *reinterpret_cast<void**>(fp) = dlsym(I.lib, name);
    if (!*fp) throw Error(std::string("CudaModule: the library has no ") + name);
  };
  sym("nfcuop_cuda_kernel", &I.kernel);
  sym("nfcuop_cuda_malloc", &I.malloc);
  sym("nfcuop_cuda_free", &I.free);
  sym("nfcuop_cuda_write", &I.write);
  sym("nfcuop_cuda_read", &I.read);
  sym("nfcuop_cuda_copy", &I.copy);
  sym("nfcuop_cuda_sync", &I.sync);
  sym("nfcuop_cuda_error", &I.error);
  m->prog_ = p;
  for (const CInput& in : p.inputs) I.bytes.push_back(static_cast<size_t>(numel(in.shape) * (in.half ? 2 : dtype_size(in.dtype))));
  for (const COutput& out : p.outputs) I.bytes.push_back(static_cast<size_t>(numel(out.shape) * (out.half ? 2 : dtype_size(out.dtype))));
  if (p.arena_bytes) I.arena = I.alloc(static_cast<size_t>(p.arena_bytes));
  return m;
}

void CudaModule::run_buffers(const std::vector<void*>& in, const std::vector<void*>& out, void* stream) {
  Impl& I = *impl_;
  const size_t ni = prog_.inputs.size(), no = prog_.outputs.size();
  if (in.size() != ni || out.size() != no)
    throw Error("CudaModule: run_buffers needs " + std::to_string(ni) + " inputs and " + std::to_string(no) + " outputs");
  std::vector<void*> b(in);
  b.insert(b.end(), out.begin(), out.end());
  b.push_back(I.arena);
  for (size_t k = 0; k < prog_.kernels.size(); k++) I.check(I.kernel(static_cast<int>(k), b.data(), stream), "kernel " + prog_.kernels[k].label);
  for (const auto& c : prog_.copies)
    I.check(I.copy(out[static_cast<size_t>(c.second)], out[static_cast<size_t>(c.first)], I.bytes[ni + static_cast<size_t>(c.second)], stream), "copying an output");
}

std::vector<Array> CudaModule::run(const std::map<std::string, Array>& feeds) {
  Impl& I = *impl_;
  const size_t ni = prog_.inputs.size();
  while (I.own.size() < I.bytes.size()) I.own.push_back(I.alloc(I.bytes[I.own.size()]));
  for (size_t k = 0; k < ni; k++) {
    const CInput& in = prog_.inputs[k];
    auto it = feeds.find(in.name);
    if (it == feeds.end()) throw Error("CudaModule: no value for input " + in.name);
    const Array& a = it->second;
    if (a.dtype != in.dtype || a.shape != in.shape)
      throw Error("CudaModule: input " + in.name + " is " + name(in.dtype) + to_string(in.shape) + ", given " + name(a.dtype) + to_string(a.shape));
    const std::vector<unsigned char> raw = in.half ? raw16_of(a, in.half) : raw_of(a);
    I.check(I.write(I.own[k], raw.data(), I.bytes[k]), "writing input " + in.name);
  }
  const auto mid = I.own.begin() + static_cast<std::ptrdiff_t>(ni);
  run_buffers({I.own.begin(), mid}, {mid, I.own.end()});
  I.check(I.sync(), "the program");
  std::vector<Array> out;
  for (size_t k = 0; k < prog_.outputs.size(); k++) {
    std::vector<unsigned char> raw(I.bytes[ni + k] + 8);
    I.check(I.read(raw.data(), I.own[ni + k], I.bytes[ni + k]), "reading an output");
    const COutput& o = prog_.outputs[k];
    out.push_back(o.half ? array16_of(o.shape, raw.data(), o.half) : array_of(o.dtype, o.shape, raw.data()));
  }
  return out;
}

double CudaModule::time_ms(int iters) {
  Impl& I = *impl_;
  if (I.own.empty()) throw Error("CudaModule: time_ms needs a run() first");
  const auto mid = I.own.begin() + static_cast<std::ptrdiff_t>(prog_.inputs.size());
  const std::vector<void*> in(I.own.begin(), mid), out(mid, I.own.end());
  std::vector<double> ts;
  for (int i = 0; i < std::max(1, iters); i++) {
    const auto t0 = std::chrono::steady_clock::now();
    run_buffers(in, out);
    I.check(I.sync(), "the program");
    ts.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
  }
  std::sort(ts.begin(), ts.end());
  return ts[ts.size() / 2];
}

std::vector<double> CudaModule::kernel_us(int iters) {
  Impl& I = *impl_;
  if (I.own.empty()) throw Error("CudaModule: kernel_us needs a run() first");
  std::vector<void*> b(I.own);
  b.push_back(I.arena);
  std::vector<double> out;
  for (size_t k = 0; k < prog_.kernels.size(); k++) {
    std::vector<double> ts;
    for (int i = 0; i < std::max(1, iters); i++) {
      const auto t0 = std::chrono::steady_clock::now();
      I.check(I.kernel(static_cast<int>(k), b.data(), nullptr), "kernel " + prog_.kernels[k].label);
      I.check(I.sync(), "kernel " + prog_.kernels[k].label);
      ts.push_back(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count());
    }
    std::sort(ts.begin(), ts.end());
    out.push_back(ts[ts.size() / 2]);
  }
  return out;
}

}  // namespace nfcuop
