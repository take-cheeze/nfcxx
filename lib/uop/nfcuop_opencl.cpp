// nfcuop OpenCL runtime: OpenCLModule over the OpenCL ICD loader, opened with dlopen (nothing links against OpenCL). The
// renderer is render_opencl in nfcuop_cgen.cpp, next to render_c's loop nests. See nfcuop_opencl.hpp.
#include "nfcuop_opencl.hpp"

#include <dlfcn.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <set>

namespace nfcuop {

namespace {

// The few OpenCL 1.2 declarations used here, so that no OpenCL header is needed to build the library.
using cl_int = int32_t;
using cl_uint = uint32_t;
using cl_ulong = uint64_t;
using cl_bitfield = cl_ulong;
using handle = void*;
const cl_uint kPlatformName = 0x0902;
const cl_bitfield kDeviceTypeGpu = 1 << 2;
const cl_uint kDeviceName = 0x102B;
const cl_uint kDeviceExtensions = 0x1030;
const cl_bitfield kQueueProfiling = 1 << 1;
const cl_bitfield kMemReadWrite = 1 << 0;
const cl_uint kProgramBuildLog = 0x1183;
const cl_uint kProfilingStart = 0x1282;
const cl_uint kProfilingEnd = 0x1283;

struct Api {
  void* lib = nullptr;
  cl_int (*GetPlatformIDs)(cl_uint, handle*, cl_uint*);
  cl_int (*GetPlatformInfo)(handle, cl_uint, size_t, void*, size_t*);
  cl_int (*GetDeviceIDs)(handle, cl_bitfield, cl_uint, handle*, cl_uint*);
  cl_int (*GetDeviceInfo)(handle, cl_uint, size_t, void*, size_t*);
  handle (*CreateContext)(const intptr_t*, cl_uint, const handle*, void*, void*, cl_int*);
  handle (*CreateCommandQueue)(handle, handle, cl_bitfield, cl_int*);
  handle (*CreateProgramWithSource)(handle, cl_uint, const char**, const size_t*, cl_int*);
  cl_int (*BuildProgram)(handle, cl_uint, const handle*, const char*, void*, void*);
  cl_int (*GetProgramBuildInfo)(handle, handle, cl_uint, size_t, void*, size_t*);
  handle (*CreateKernel)(handle, const char*, cl_int*);
  cl_int (*GetKernelWorkGroupInfo)(handle, handle, cl_uint, size_t, void*, size_t*) = nullptr;
  cl_int (*SetKernelArg)(handle, cl_uint, size_t, const void*);
  handle (*CreateBuffer)(handle, cl_bitfield, size_t, void*, cl_int*);
  cl_int (*EnqueueWriteBuffer)(handle, handle, cl_uint, size_t, size_t, const void*, cl_uint, const handle*, handle*);
  cl_int (*EnqueueReadBuffer)(handle, handle, cl_uint, size_t, size_t, void*, cl_uint, const handle*, handle*);
  cl_int (*EnqueueCopyBuffer)(handle, handle, handle, size_t, size_t, size_t, cl_uint, const handle*, handle*);
  cl_int (*EnqueueCopyBufferRect)(handle, handle, handle, const size_t*, const size_t*, const size_t*, size_t, size_t, size_t, size_t,
                                  cl_uint, const handle*, handle*);
  cl_int (*EnqueueFillBuffer)(handle, handle, const void*, size_t, size_t, size_t, cl_uint, const handle*, handle*) = nullptr;
  cl_int (*EnqueueNDRangeKernel)(handle, handle, cl_uint, const size_t*, const size_t*, const size_t*, cl_uint, const handle*, handle*);
  cl_int (*Finish)(handle);
  cl_int (*GetEventProfilingInfo)(handle, cl_uint, size_t, void*, size_t*);
  cl_int (*ReleaseEvent)(handle);
  cl_int (*ReleaseMemObject)(handle);
  cl_int (*ReleaseKernel)(handle);
  cl_int (*ReleaseProgram)(handle);
  cl_int (*ReleaseCommandQueue)(handle);
  cl_int (*ReleaseContext)(handle);
};

// The loader, opened once per library name (never closed: the driver keeps threads).
bool load_api(const std::string& library, Api* api, std::string* why) {
  static std::map<std::string, Api> cache;
  auto it = cache.find(library);
  if (it != cache.end()) {
    *api = it->second;
    return true;
  }
  Api a;
  a.lib = dlopen(library.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (!a.lib) {
    if (why) *why = "cannot open " + library + ": " + dlerror();
    return false;
  }
  bool ok = true;
  auto sym = [&](const char* n, auto** fp) {
    void* p = dlsym(a.lib, n);
    if (!p) {
      ok = false;
      if (why) *why = library + " has no " + n;
    }
    *reinterpret_cast<void**>(fp) = p;
  };
  sym("clGetPlatformIDs", &a.GetPlatformIDs);
  sym("clGetPlatformInfo", &a.GetPlatformInfo);
  sym("clGetDeviceIDs", &a.GetDeviceIDs);
  sym("clGetDeviceInfo", &a.GetDeviceInfo);
  sym("clCreateContext", &a.CreateContext);
  sym("clCreateCommandQueue", &a.CreateCommandQueue);
  sym("clCreateProgramWithSource", &a.CreateProgramWithSource);
  sym("clBuildProgram", &a.BuildProgram);
  sym("clGetProgramBuildInfo", &a.GetProgramBuildInfo);
  sym("clCreateKernel", &a.CreateKernel);
  a.GetKernelWorkGroupInfo = reinterpret_cast<decltype(a.GetKernelWorkGroupInfo)>(dlsym(a.lib, "clGetKernelWorkGroupInfo"));
  sym("clSetKernelArg", &a.SetKernelArg);
  sym("clCreateBuffer", &a.CreateBuffer);
  sym("clEnqueueWriteBuffer", &a.EnqueueWriteBuffer);
  sym("clEnqueueReadBuffer", &a.EnqueueReadBuffer);
  sym("clEnqueueCopyBuffer", &a.EnqueueCopyBuffer);
  sym("clEnqueueCopyBufferRect", &a.EnqueueCopyBufferRect);
  a.EnqueueFillBuffer = reinterpret_cast<decltype(a.EnqueueFillBuffer)>(dlsym(a.lib, "clEnqueueFillBuffer"));
  sym("clEnqueueNDRangeKernel", &a.EnqueueNDRangeKernel);
  sym("clFinish", &a.Finish);
  sym("clGetEventProfilingInfo", &a.GetEventProfilingInfo);
  sym("clReleaseEvent", &a.ReleaseEvent);
  sym("clReleaseMemObject", &a.ReleaseMemObject);
  sym("clReleaseKernel", &a.ReleaseKernel);
  sym("clReleaseProgram", &a.ReleaseProgram);
  sym("clReleaseCommandQueue", &a.ReleaseCommandQueue);
  sym("clReleaseContext", &a.ReleaseContext);
  if (!ok) return false;
  cache[library] = a;
  *api = a;
  return true;
}

std::string info_string(const Api& api, handle obj, cl_uint what, bool device) {
  size_t n = 0;
  if ((device ? api.GetDeviceInfo(obj, what, 0, nullptr, &n) : api.GetPlatformInfo(obj, what, 0, nullptr, &n)) != 0) return "";
  std::string s(n, '\0');
  if ((device ? api.GetDeviceInfo(obj, what, n, &s[0], nullptr) : api.GetPlatformInfo(obj, what, n, &s[0], nullptr)) != 0) return "";
  while (!s.empty() && s.back() == '\0') s.pop_back();
  return s;
}

// The GPU of `dev`: the index-th GPU of the first platform whose name contains dev.platform (else of the first platform with
// GPUs). False with the reason when there is none.
bool find_device(const Api& api, const OpenCLDevice& dev, handle* out, std::string* name, std::string* exts, std::string* why) {
  cl_uint np = 0;
  if (api.GetPlatformIDs(0, nullptr, &np) != 0 || np == 0) {
    if (why) *why = "no OpenCL platform";
    return false;
  }
  std::vector<handle> plats(np);
  api.GetPlatformIDs(np, plats.data(), nullptr);
  std::vector<handle> order;
  for (handle p : plats) if (info_string(api, p, kPlatformName, false).find(dev.platform) != std::string::npos) order.push_back(p);
  for (handle p : plats) if (std::find(order.begin(), order.end(), p) == order.end()) order.push_back(p);
  for (handle p : order) {
    cl_uint nd = 0;
    if (api.GetDeviceIDs(p, kDeviceTypeGpu, 0, nullptr, &nd) != 0 || nd == 0) continue;
    std::vector<handle> devs(nd);
    api.GetDeviceIDs(p, kDeviceTypeGpu, nd, devs.data(), nullptr);
    if (dev.index < 0 || static_cast<cl_uint>(dev.index) >= nd) {
      if (why) *why = "the platform " + info_string(api, p, kPlatformName, false) + " has " + std::to_string(nd) + " GPU(s), not index " + std::to_string(dev.index);
      return false;
    }
    *out = devs[static_cast<size_t>(dev.index)];
    *name = info_string(api, *out, kDeviceName, true);
    *exts = info_string(api, *out, kDeviceExtensions, true);
    return true;
  }
  if (why) *why = "no OpenCL GPU";
  return false;
}

bool has_dpas(const std::string& exts) {
  // The tf32 extension exists only on parts with 16-lane DPAS (Xe-HPC, Xe2), which the XMX kernels need.
  return exts.find("cl_intel_subgroup_matrix_multiply_accumulate_tf32") != std::string::npos;
}

void check(cl_int rc, const char* what) {
  if (rc != 0) throw Error(std::string("OpenCLModule: ") + what + " failed (OpenCL error " + std::to_string(rc) + ")");
}

int64_t dtype_size(DType d) {
  switch (d) {
    case DType::Bool: case DType::Int8: return 1;
    case DType::Int32: case DType::Float32: return 4;
    case DType::Int64: case DType::Float64: return 8;
  }
  return 8;
}

std::vector<unsigned char> raw_of(const Array& a) {
  const size_t sz = static_cast<size_t>(dtype_size(a.dtype));
  std::vector<unsigned char> raw(sz * a.data.size() + 8);
  for (size_t k = 0; k < a.data.size(); k++) {
    const Scalar& s = a.data[k];
    unsigned char* p = raw.data() + k * sz;
    switch (a.dtype) {
      case DType::Bool: *p = s.i ? 1 : 0; break;
      case DType::Int32: { int32_t v = static_cast<int32_t>(s.i); std::memcpy(p, &v, 4); break; }
      case DType::Int64: { int64_t v = s.i; std::memcpy(p, &v, 8); break; }
      case DType::Int8: { int8_t v = static_cast<int8_t>(s.i); std::memcpy(p, &v, 1); break; }
      case DType::Float32: { float v = static_cast<float>(s.f); std::memcpy(p, &v, 4); break; }
      case DType::Float64: { double v = s.f; std::memcpy(p, &v, 8); break; }
    }
  }
  return raw;
}

// Float32 to 16 bits, rounded to nearest even: fp16 ('h', the device's convert_half_rte) or bf16 ('b').
uint16_t to16(float f, char fmt) {
  uint32_t x;
  std::memcpy(&x, &f, 4);
  if (fmt == 'b') {
    if ((x & 0x7fffffffu) > 0x7f800000u) return static_cast<uint16_t>((x >> 16) | 0x40);   // NaN stays NaN
    return static_cast<uint16_t>((x + 0x7fffu + ((x >> 16) & 1)) >> 16);
  }
  const uint32_t sign = (x >> 16) & 0x8000u, ax = x & 0x7fffffffu;
  if (ax > 0x7f800000u) return static_cast<uint16_t>(sign | 0x7e00u);
  if (ax >= 0x477ff000u) return static_cast<uint16_t>(sign | 0x7c00u);   // rounds past 65504: infinity
  if (ax < 0x38800000u) {   // a subnormal half (or zero): the value in units of 2^-24, rounded to nearest even
    const float a = std::fabs(f) * 16777216.0f;
    const float r = std::nearbyint(a);
    return static_cast<uint16_t>(sign | static_cast<uint32_t>(r));
  }
  const uint32_t m = ax + 0xfffu + ((ax >> 13) & 1);   // round the 13 dropped bits to nearest even
  return static_cast<uint16_t>(sign | ((m - 0x38000000u) >> 13));
}

std::vector<unsigned char> raw16_of(const Array& a, char fmt) {
  std::vector<unsigned char> raw(2 * a.data.size() + 8);
  for (size_t k = 0; k < a.data.size(); k++) {
    const uint16_t v = to16(static_cast<float>(a.data[k].f), fmt);
    std::memcpy(raw.data() + 2 * k, &v, 2);
  }
  return raw;
}

// 16 bits (fp16 'h' or bf16 'b') to the Float32 value, exactly
float from16(uint16_t v, char fmt) {
  uint32_t x;
  if (fmt == 'b') {
    x = static_cast<uint32_t>(v) << 16;
  } else {
    const uint32_t sign = (v & 0x8000u) << 16, e = (v >> 10) & 0x1f, m = v & 0x3ffu;
    if (e == 0) {   // zero or a subnormal half: m * 2^-24
      const float f = static_cast<float>(m) * 5.9604644775390625e-8f;
      std::memcpy(&x, &f, 4);
      x |= sign;
    } else if (e == 31) {
      x = sign | 0x7f800000u | (m << 13);
    } else {
      x = sign | ((e + 112) << 23) | (m << 13);
    }
  }
  float f;
  std::memcpy(&f, &x, 4);
  return f;
}

Array array16_of(const Shape& shape, const unsigned char* raw, char fmt) {
  Array a;
  a.dtype = DType::Float32;
  a.shape = shape;
  a.data.resize(static_cast<size_t>(numel(shape)));
  for (size_t k = 0; k < a.data.size(); k++) {
    uint16_t v;
    std::memcpy(&v, raw + 2 * k, 2);
    a.data[k].f = from16(v, fmt);
  }
  return a;
}

Array array_of(DType d, const Shape& shape, const unsigned char* raw) {
  Array a;
  a.dtype = d;
  a.shape = shape;
  const size_t sz = static_cast<size_t>(dtype_size(d));
  a.data.reserve(static_cast<size_t>(numel(shape)));
  for (int64_t k = 0; k < numel(shape); k++) {
    const unsigned char* p = raw + static_cast<size_t>(k) * sz;
    switch (d) {
      case DType::Bool: a.data.push_back(Scalar::from_int(d, *p != 0)); break;
      case DType::Int32: { int32_t v; std::memcpy(&v, p, 4); a.data.push_back(Scalar::from_int(d, v)); break; }
      case DType::Int64: { int64_t v; std::memcpy(&v, p, 8); a.data.push_back(Scalar::from_int(d, v)); break; }
      case DType::Int8: { int8_t v; std::memcpy(&v, p, 1); a.data.push_back(Scalar::from_int(d, v)); break; }
      case DType::Float32: { float v; std::memcpy(&v, p, 4); a.data.push_back(Scalar::from_double(d, v)); break; }
      case DType::Float64: { double v; std::memcpy(&v, p, 8); a.data.push_back(Scalar::from_double(d, v)); break; }
    }
  }
  return a;
}

}  // namespace

OpenCLDevice OpenCLDevice::from_env() {
  OpenCLDevice d;
  if (const char* e = std::getenv("NFCUOP_OPENCL_LIB")) if (*e) d.library = e;
  if (const char* e = std::getenv("NFCUOP_OPENCL_PLATFORM")) if (*e) d.platform = e;
  if (const char* e = std::getenv("NFCUOP_OPENCL_DEVICE")) if (*e) d.index = std::atoi(e);
  return d;
}

bool opencl_available(std::string* why, bool* dpas, const OpenCLDevice& dev) {
  Api api;
  if (!load_api(dev.library, &api, why)) return false;
  handle d = nullptr;
  std::string name, exts;
  if (!find_device(api, dev, &d, &name, &exts, why)) return false;
  if (dpas) *dpas = has_dpas(exts);
  return true;
}

struct OpenCLContext::Impl {
  Api api;
  handle device = nullptr, context = nullptr, queue = nullptr;
  std::string name, exts;
  handle scratch = nullptr;   // the arena of the modules built on this context (one runs at a time: one in-order queue)
  size_t scratch_bytes = 0;
  ~Impl() {
    if (scratch) api.ReleaseMemObject(scratch);
    if (queue) api.ReleaseCommandQueue(queue);
    if (context) api.ReleaseContext(context);
  }
};

std::shared_ptr<OpenCLContext> OpenCLContext::open(const OpenCLDevice& dev) {
  std::shared_ptr<OpenCLContext> c(new OpenCLContext());
  c->impl_.reset(new Impl());
  Impl& I = *c->impl_;
  std::string why;
  if (!load_api(dev.library, &I.api, &why)) throw Error("OpenCLModule: " + why);
  if (!find_device(I.api, dev, &I.device, &I.name, &I.exts, &why)) throw Error("OpenCLModule: " + why);
  cl_int rc = 0;
  I.context = I.api.CreateContext(nullptr, 1, &I.device, nullptr, nullptr, &rc);
  check(rc, "clCreateContext");
  I.queue = I.api.CreateCommandQueue(I.context, I.device, kQueueProfiling, &rc);
  check(rc, "clCreateCommandQueue");
  return c;
}

OpenCLContext::OpenCLContext() = default;
OpenCLContext::~OpenCLContext() = default;
const std::string& OpenCLContext::device_name() const { return impl_->name; }

void* OpenCLContext::alloc(size_t bytes) {
  cl_int rc = 0;
  handle h = impl_->api.CreateBuffer(impl_->context, kMemReadWrite, std::max<size_t>(bytes, 16), nullptr, &rc);
  check(rc, "clCreateBuffer");
  return h;
}

void OpenCLContext::free(void* buf) {
  if (buf) impl_->api.ReleaseMemObject(buf);
}

void OpenCLContext::write(void* buf, const void* src, size_t bytes, size_t offset) {
  if (bytes) check(impl_->api.EnqueueWriteBuffer(impl_->queue, buf, 1, offset, bytes, src, 0, nullptr, nullptr), "clEnqueueWriteBuffer");
}

void OpenCLContext::read(void* buf, void* dst, size_t bytes, size_t offset) {
  if (bytes) check(impl_->api.EnqueueReadBuffer(impl_->queue, buf, 1, offset, bytes, dst, 0, nullptr, nullptr), "clEnqueueReadBuffer");
}

void OpenCLContext::copy_rect(void* src, void* dst, size_t rows, size_t row_bytes, size_t src_offset, size_t src_pitch, size_t dst_offset,
                              size_t dst_pitch) {
  if (!rows || !row_bytes) return;
  // offsets as origins in bytes on the first axis (with the pitches given, OpenCL adds origin[1] * pitch)
  const size_t so[3] = {src_offset, 0, 0}, dor[3] = {dst_offset, 0, 0}, region[3] = {row_bytes, rows, 1};
  check(impl_->api.EnqueueCopyBufferRect(impl_->queue, src, dst, so, dor, region, src_pitch, 0, dst_pitch, 0, 0, nullptr, nullptr),
        "clEnqueueCopyBufferRect");
}

void OpenCLContext::copy(void* src, void* dst, size_t bytes, size_t src_offset, size_t dst_offset) {
  if (bytes) check(impl_->api.EnqueueCopyBuffer(impl_->queue, src, dst, src_offset, dst_offset, bytes, 0, nullptr, nullptr), "clEnqueueCopyBuffer");
}

void OpenCLContext::zero(void* buf, size_t bytes) {
  if (!bytes) return;
  if (impl_->api.EnqueueFillBuffer && bytes % 4 == 0) {
    const uint32_t z = 0;
    check(impl_->api.EnqueueFillBuffer(impl_->queue, buf, &z, 4, 0, bytes, 0, nullptr, nullptr), "clEnqueueFillBuffer");
    return;
  }
  const std::vector<unsigned char> z(bytes, 0);
  write(buf, z.data(), bytes);
}

void OpenCLContext::finish() { check(impl_->api.Finish(impl_->queue), "clFinish"); }

size_t OpenCLContext::scratch_bytes() const { return impl_->scratch_bytes; }

void OpenCLContext::release_scratch() {
  finish();
  if (impl_->scratch) impl_->api.ReleaseMemObject(impl_->scratch);
  impl_->scratch = nullptr;
  impl_->scratch_bytes = 0;
}

void* OpenCLContext::scratch(size_t bytes) {
  Impl& I = *impl_;
  if (bytes > I.scratch_bytes || !I.scratch) {
    if (I.scratch) {
      finish();
      I.api.ReleaseMemObject(I.scratch);
      I.scratch = nullptr;
    }
    I.scratch = alloc(bytes);
    I.scratch_bytes = std::max<size_t>(bytes, 16);
  }
  return I.scratch;
}

struct OpenCLModule::Impl {
  std::shared_ptr<OpenCLContext> ctx;
  Api api;
  handle device = nullptr, context = nullptr, queue = nullptr, program = nullptr;
  handle program256 = nullptr;   // the same source built with 256 registers per thread, for the kernels that ask for it
  std::vector<handle> kernels;
  std::vector<handle> buffers;    // inputs, outputs, arena (nullptr when empty); empty for a module on a shared context
  std::vector<size_t> bytes;      // of each buffer
  ~Impl() {
    for (handle k : kernels) if (k) api.ReleaseKernel(k);
    for (handle b : buffers) if (b) api.ReleaseMemObject(b);
    if (program) api.ReleaseProgram(program);
    if (program256) api.ReleaseProgram(program256);
  }
};

std::shared_ptr<OpenCLModule> OpenCLModule::build(const OpenCLProgram& p, const OpenCLDevice& dev) {
  return build_on(p, OpenCLContext::open(dev), true);
}

std::shared_ptr<OpenCLModule> OpenCLModule::build(const OpenCLProgram& p, const std::shared_ptr<OpenCLContext>& ctx) {
  return build_on(p, ctx, false);
}

std::shared_ptr<OpenCLModule> OpenCLModule::build_on(const OpenCLProgram& p, const std::shared_ptr<OpenCLContext>& ctx, bool own) {
  std::shared_ptr<OpenCLModule> m(new OpenCLModule());
  m->prog_ = p;
  m->impl_.reset(new Impl());
  Impl& I = *m->impl_;
  I.ctx = ctx;
  const OpenCLContext::Impl& C = *ctx->impl_;
  I.api = C.api;
  I.device = C.device;
  I.context = C.context;
  I.queue = C.queue;
  m->device_name_ = C.name;
  if (p.xmx_kernels > 0 && !has_dpas(C.exts))
    throw Error("OpenCLModule: the program has XMX kernels and " + m->device_name_ + " has no 16-lane DPAS with tf32 (render with xmx = false)");
  cl_int rc = 0;
  const std::string flags = std::getenv("NFCUOP_OPENCL_FLAGS") ? std::getenv("NFCUOP_OPENCL_FLAGS") : "-cl-std=CL2.0 -cl-fp32-correctly-rounded-divide-sqrt";
  auto build_program = [&](const std::string& source, const std::string& f) {
    const char* src = source.c_str();
    handle prog = I.api.CreateProgramWithSource(I.context, 1, &src, nullptr, &rc);
    check(rc, "clCreateProgramWithSource");
    if (I.api.BuildProgram(prog, 1, &I.device, f.c_str(), nullptr, nullptr) != 0) {
      size_t n = 0;
      I.api.GetProgramBuildInfo(prog, I.device, kProgramBuildLog, 0, nullptr, &n);
      std::string log(n, '\0');
      I.api.GetProgramBuildInfo(prog, I.device, kProgramBuildLog, n, &log[0], nullptr);
      I.api.ReleaseProgram(prog);
      throw Error("OpenCLModule: the program does not build on " + m->device_name_ + " (" + f + "):\n" + log);
    }
    return prog;
  };
  I.program = build_program(p.source, flags);
  // Register mode is per program: the kernels that hold large tiles (OpenCLKernel::grf256) are a second program, so that the
  // others keep 128 registers and twice the threads.
  if (!p.source256.empty()) I.program256 = build_program(p.source256, flags + " -cl-intel-256-GRF-per-thread");
  // buffers: inputs, outputs, arena
  for (const CInput& in : p.inputs) I.bytes.push_back(static_cast<size_t>(numel(in.shape) * (in.half ? 2 : dtype_size(in.dtype))));
  for (const COutput& out : p.outputs) I.bytes.push_back(static_cast<size_t>(numel(out.shape) * (out.half ? 2 : dtype_size(out.dtype))));
  I.bytes.push_back(static_cast<size_t>(p.arena_bytes));
  if (own)
    for (size_t b : I.bytes) {
      handle h = I.api.CreateBuffer(I.context, kMemReadWrite, std::max<size_t>(b, 16), nullptr, &rc);
      check(rc, "clCreateBuffer");
      I.buffers.push_back(h);
    }
  for (const OpenCLKernel& k : p.kernels) {
    handle h = I.api.CreateKernel(k.grf256 ? I.program256 : I.program, k.name.c_str(), &rc);
    check(rc, "clCreateKernel");
    I.kernels.push_back(h);
    if (std::getenv("NFCUOP_OPENCL_SPILL") && I.api.GetKernelWorkGroupInfo) {   // the registers spilled to memory, per kernel (Intel)
      cl_ulong spill = 0;
      if (I.api.GetKernelWorkGroupInfo(h, I.device, 0x4109, sizeof spill, &spill, nullptr) == 0 && spill)
        std::fprintf(stderr, "nfcuop_opencl: %s (%s) spills %llu bytes\n", k.name.c_str(), k.label.c_str(), static_cast<unsigned long long>(spill));
    }
    if (own)
      for (size_t a = 0; a < k.args.size(); a++)
        check(I.api.SetKernelArg(h, static_cast<cl_uint>(a), sizeof(handle), &I.buffers[static_cast<size_t>(k.args[a])]), "clSetKernelArg");
  }
  return m;
}

void OpenCLModule::run_buffers(const std::vector<void*>& in, const std::vector<void*>& out, bool wait) {
  Impl& I = *impl_;
  const size_t ni = prog_.inputs.size(), no = prog_.outputs.size();
  if (in.size() != ni || out.size() != no)
    throw Error("OpenCLModule: run_buffers needs " + std::to_string(ni) + " inputs and " + std::to_string(no) + " outputs");
  if (!I.buffers.empty()) throw Error("OpenCLModule: run_buffers is for a module built on an OpenCLContext");
  std::vector<handle> bufs(in.begin(), in.end());
  bufs.insert(bufs.end(), out.begin(), out.end());
  bufs.push_back(prog_.arena_bytes ? I.ctx->scratch(static_cast<size_t>(prog_.arena_bytes)) : nullptr);
  for (size_t b = 0; b < bufs.size(); b++)
    if (!bufs[b] && I.bytes[b]) throw Error("OpenCLModule: run_buffers: no buffer for " + std::string(b < ni ? "input " + prog_.inputs[b].name : "an output"));
  for (size_t k = 0; k < prog_.kernels.size(); k++) {
    const OpenCLKernel& kn = prog_.kernels[k];
    for (size_t a = 0; a < kn.args.size(); a++)
      check(I.api.SetKernelArg(I.kernels[k], static_cast<cl_uint>(a), sizeof(handle), &bufs[static_cast<size_t>(kn.args[a])]), "clSetKernelArg");
  }
  // NFCUOP_OPENCL_PROFILE=1: time every kernel (each run then waits), summed per kernel and printed to stderr when the
  // module goes away, with the kernels' labels
  static const bool prof = std::getenv("NFCUOP_OPENCL_PROFILE") && std::string(std::getenv("NFCUOP_OPENCL_PROFILE")) != "0";
  enqueue_on(bufs, prof, wait);
  if (prof) {
    prof_us_.resize(kernel_us_.size(), 0.0);
    for (size_t k = 0; k < kernel_us_.size(); k++) prof_us_[k] += kernel_us_[k];
    prof_runs_++;
  }
}

void OpenCLModule::enqueue_all(bool profile) { enqueue_on(impl_->buffers, profile, true); }

void OpenCLModule::enqueue_on(const std::vector<void*>& buffers, bool profile, bool wait) {
  Impl& I = *impl_;
  std::vector<handle> events(profile ? prog_.kernels.size() : 0, nullptr);
  for (size_t k = 0; k < prog_.kernels.size(); k++) {
    const OpenCLKernel& kn = prog_.kernels[k];
    size_t g[3], l[3];
    cl_uint dims = 1;
    for (int d = 0; d < 3; d++) {
      g[d] = static_cast<size_t>(kn.global[d]);
      l[d] = static_cast<size_t>(kn.local[d]);
      if (kn.global[d] > 1 || kn.local[d] > 1) dims = static_cast<cl_uint>(d + 1);
    }
    check(I.api.EnqueueNDRangeKernel(I.queue, I.kernels[k], dims, nullptr, g, kn.local[0] ? l : nullptr, 0, nullptr,
                                     profile ? &events[k] : nullptr), "clEnqueueNDRangeKernel");
  }
  const size_t ni = prog_.inputs.size();
  for (const auto& c : prog_.copies)
    check(I.api.EnqueueCopyBuffer(I.queue, buffers[ni + static_cast<size_t>(c.first)], buffers[ni + static_cast<size_t>(c.second)], 0, 0,
                                  I.bytes[ni + static_cast<size_t>(c.second)], 0, nullptr, nullptr), "clEnqueueCopyBuffer");
  if (wait || profile) check(I.api.Finish(I.queue), "clFinish");
  if (profile) {
    kernel_us_.assign(events.size(), 0.0);
    for (size_t k = 0; k < events.size(); k++) {
      cl_ulong b = 0, e = 0;
      I.api.GetEventProfilingInfo(events[k], kProfilingStart, sizeof b, &b, nullptr);
      I.api.GetEventProfilingInfo(events[k], kProfilingEnd, sizeof e, &e, nullptr);
      kernel_us_[k] = static_cast<double>(e - b) / 1e3;
      I.api.ReleaseEvent(events[k]);
    }
  }
}

std::vector<Array> OpenCLModule::run(const std::map<std::string, Array>& feeds) {
  Impl& I = *impl_;
  for (size_t k = 0; k < prog_.inputs.size(); k++) {
    const CInput& in = prog_.inputs[k];
    auto it = feeds.find(in.name);
    if (it == feeds.end()) throw Error("OpenCLModule: no value for input " + in.name);
    const Array& a = it->second;
    if (a.dtype != in.dtype || a.shape != in.shape)
      throw Error("OpenCLModule: input " + in.name + " is " + name(in.dtype) + to_string(in.shape) + ", given " + name(a.dtype) + to_string(a.shape));
    const std::vector<unsigned char> raw = in.half ? raw16_of(a, in.half) : raw_of(a);   // a half input: rounded here
    if (I.bytes[k]) check(I.api.EnqueueWriteBuffer(I.queue, I.buffers[k], 1, 0, I.bytes[k], raw.data(), 0, nullptr, nullptr), "clEnqueueWriteBuffer");
  }
  enqueue_all(true);
  std::vector<Array> out;
  const size_t ni = prog_.inputs.size();
  for (size_t k = 0; k < prog_.outputs.size(); k++) {
    std::vector<unsigned char> raw(I.bytes[ni + k] + 8);
    if (I.bytes[ni + k])
      check(I.api.EnqueueReadBuffer(I.queue, I.buffers[ni + k], 1, 0, I.bytes[ni + k], raw.data(), 0, nullptr, nullptr), "clEnqueueReadBuffer");
    const COutput& o = prog_.outputs[k];
    out.push_back(o.half ? array16_of(o.shape, raw.data(), o.half) : array_of(o.dtype, o.shape, raw.data()));   // a half output: widened
  }
  return out;
}

void OpenCLModule::run_raw(const std::vector<const void*>& in, const std::vector<void*>& out) {
  Impl& I = *impl_;
  const size_t ni = prog_.inputs.size(), no = prog_.outputs.size();
  if (in.size() != ni || out.size() != no) throw Error("OpenCLModule: run_raw needs " + std::to_string(ni) + " inputs and " + std::to_string(no) + " outputs");
  for (size_t k = 0; k < ni; k++)
    if (I.bytes[k]) check(I.api.EnqueueWriteBuffer(I.queue, I.buffers[k], 1, 0, I.bytes[k], in[k], 0, nullptr, nullptr), "clEnqueueWriteBuffer");
  enqueue_all(true);
  for (size_t k = 0; k < no; k++)
    if (I.bytes[ni + k]) check(I.api.EnqueueReadBuffer(I.queue, I.buffers[ni + k], 1, 0, I.bytes[ni + k], out[k], 0, nullptr, nullptr), "clEnqueueReadBuffer");
}

double OpenCLModule::time_ms(int iters) {
  std::vector<double> ts;
  for (int i = 0; i < std::max(1, iters); i++) {
    const auto t0 = std::chrono::steady_clock::now();
    enqueue_all(false);
    ts.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
  }
  std::sort(ts.begin(), ts.end());
  return ts[ts.size() / 2];
}

OpenCLModule::OpenCLModule() = default;
OpenCLModule::~OpenCLModule() {
  if (!prof_runs_) return;
  double total = 0;
  for (double t : prof_us_) total += t;
  std::fprintf(stderr, "[nfcuop profile] %zu kernels, %ld runs, %.1f us/run\n", prof_us_.size(), prof_runs_, total / prof_runs_);
  for (size_t k = 0; k < prof_us_.size(); k++)
    std::fprintf(stderr, "[nfcuop profile]   %8.1f us  %s\n", prof_us_[k] / prof_runs_, prog_.kernels[k].label.c_str());
}

}  // namespace nfcuop
