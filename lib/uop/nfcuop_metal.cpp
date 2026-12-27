// nfcuop Metal runtime: MetalModule over Metal.framework, called through the Objective-C runtime (nfcuop_objc.hpp). The renderer
// is render_metal in nfcuop_cgen.cpp, next to render_opencl. See nfcuop_metal.hpp.
#include "nfcuop_metal.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>

#include "nfcuop_objc.hpp"
#include "nfcuop_raw.hpp"

namespace nfcuop {
namespace {

using objc::id;
using objc::send;

struct Size {   // MTLSize
  unsigned long w, h, d;
};

const long kFamilyApple7 = 1007;            // MTLGPUFamilyApple7: SIMD-group matrices (M1)
const unsigned long kSimdWidth = 32;        // what render_metal writes its SIMD-group kernels for
const unsigned long kStorageShared = 0;     // MTLResourceStorageModeShared

// The system's GPU, or nullptr with the reason. Kept for the process.
id device(std::string* why) {
  static std::string reason;
  static id dev = []() -> id {
    if (!objc::rt().ok) {
      reason = "Metal is on macOS only";
      return nullptr;
    }
    objc::Pool pool;
    void* h = dlopen("/System/Library/Frameworks/Metal.framework/Metal", RTLD_NOW | RTLD_GLOBAL);
    auto create = h ? reinterpret_cast<id (*)()>(dlsym(h, "MTLCreateSystemDefaultDevice")) : nullptr;
    id d = create ? create() : nullptr;
    if (!d) {
      reason = "no Metal device";
      return nullptr;
    }
    if (!send<bool>(d, "supportsFamily:", kFamilyApple7)) {
      reason = objc::text(send(d, "name")) + " has no SIMD-group matrix products (Apple silicon does)";
      return nullptr;
    }
    return d;
  }();
  if (!dev && why) *why = reason;
  return dev;
}

}  // namespace

bool metal_available(std::string* why) { return device(why) != nullptr; }

struct MetalModule::Impl {
  id device = nullptr, queue = nullptr, library = nullptr;
  std::vector<id> pipelines, buffers;   // buffers: inputs, outputs, arena
  std::vector<size_t> bytes;
  std::map<size_t, size_t> states;      // input -> the output that is its next value
  std::vector<bool> given;              // inputs with a value that runs need not give
  bool next_value(size_t output) const {
    for (const auto& s : states) if (s.second == output) return true;
    return false;
  }
  ~Impl() {
    for (id p : pipelines) objc::release(p);
    for (id b : buffers) objc::release(b);
    objc::release(library);
    objc::release(queue);
  }
  void* data(size_t b) const { return send<void*>(buffers[b], "contents"); }
};

MetalModule::MetalModule() = default;
MetalModule::~MetalModule() = default;

std::shared_ptr<MetalModule> MetalModule::build(const MetalProgram& p, const std::map<std::string, int>& state) {
  std::string why;
  id dev = device(&why);
  if (!dev) throw Error("MetalModule: " + why);
  objc::Pool pool;
  std::shared_ptr<MetalModule> m(new MetalModule());
  m->prog_ = p;
  m->impl_.reset(new Impl());
  Impl& I = *m->impl_;
  I.device = dev;
  m->device_name_ = objc::text(send(dev, "name"));
  I.queue = send(dev, "newCommandQueue");
  if (!I.queue) throw Error("MetalModule: no command queue");
  id opts = send(send(objc::cls("MTLCompileOptions"), "alloc"), "init");
  send(opts, "autorelease");
  // no fast math: NaN and infinity count, and nothing is reassociated (mathMode is macOS 15's name for it)
  if (send<bool>(opts, "respondsToSelector:", objc::rt().registerName("setMathMode:"))) send<void>(opts, "setMathMode:", 0L);
  else send<void>(opts, "setFastMathEnabled:", false);
  id err = nullptr;
  I.library = send(dev, "newLibraryWithSource:options:error:", objc::str(p.source), opts, &err);
  if (!I.library) throw Error("MetalModule: the program does not build on " + m->device_name_ + ":\n" + objc::error_text(err));
  for (const MetalKernel& k : p.kernels) {
    id fn = send(I.library, "newFunctionWithName:", objc::str(k.name));
    if (!fn) throw Error("MetalModule: no function " + k.name);
    err = nullptr;
    id pso = send(dev, "newComputePipelineStateWithFunction:error:", fn, &err);
    objc::release(fn);
    if (!pso) throw Error("MetalModule: no pipeline for " + k.name + " (" + k.label + "): " + objc::error_text(err));
    I.pipelines.push_back(pso);
    const unsigned long width = send<unsigned long>(pso, "threadExecutionWidth");
    if (k.group[0] && width != kSimdWidth)
      throw Error("MetalModule: " + k.label + " needs SIMD-groups of " + std::to_string(kSimdWidth) + ", and has " + std::to_string(width));
  }
  for (const CInput& in : p.inputs) I.bytes.push_back(static_cast<size_t>(numel(in.shape) * (in.half ? 2 : dtype_size(in.dtype))));
  for (const COutput& out : p.outputs) I.bytes.push_back(static_cast<size_t>(numel(out.shape) * dtype_size(out.dtype)));
  I.bytes.push_back(static_cast<size_t>(p.arena_bytes));
  for (size_t b : I.bytes) {
    id buf = send(dev, "newBufferWithLength:options:", static_cast<unsigned long>(std::max<size_t>(b, 16)), kStorageShared);
    if (!buf) throw Error("MetalModule: no buffer of " + std::to_string(b) + " bytes on " + m->device_name_);
    I.buffers.push_back(buf);
  }
  I.given.assign(p.inputs.size(), false);
  for (const auto& [name, number] : state) {
    const size_t in = m->input(name), out = static_cast<size_t>(number);
    if (number < 0 || out >= p.outputs.size()) throw Error("MetalModule: the state " + name + " has no output " + std::to_string(number));
    if (I.next_value(out)) throw Error("MetalModule: output " + std::to_string(number) + " is the next value of two states");
    if (p.inputs[in].half) throw Error("MetalModule: the state " + name + " is an input in 16 bits, and its next value is not");
    if (p.inputs[in].dtype != p.outputs[out].dtype || p.inputs[in].shape != p.outputs[out].shape)
      throw Error("MetalModule: the state " + name + " is " + to_string(p.inputs[in].shape) + ", its next value another shape or type");
    I.states[in] = out;
    I.given[in] = true;
    std::memset(I.data(in), 0, I.bytes[in]);
  }
  return m;
}

// Kernels first..last in one command buffer, waited for. The encoder is serial: a kernel sees what the ones before it wrote.
void MetalModule::execute(size_t first, size_t last, bool copies, double* gpu_us) {
  Impl& I = *impl_;
  objc::Pool pool;
  id cb = send(I.queue, "commandBuffer");
  if (last > first) {
    id enc = send(cb, "computeCommandEncoder");
    for (size_t k = first; k < last; k++) {
      const MetalKernel& kn = prog_.kernels[k];
      send<void>(enc, "setComputePipelineState:", I.pipelines[k]);
      for (size_t a = 0; a < kn.args.size(); a++)
        send<void>(enc, "setBuffer:offset:atIndex:", I.buffers[static_cast<size_t>(kn.args[a])], 0UL, static_cast<unsigned long>(a));
      const Size t{static_cast<unsigned long>(kn.threads[0]), static_cast<unsigned long>(kn.threads[1]), static_cast<unsigned long>(kn.threads[2])};
      Size g{static_cast<unsigned long>(kn.group[0]), static_cast<unsigned long>(kn.group[1]), static_cast<unsigned long>(kn.group[2])};
      if (!g.w) g.w = std::min(t.w, send<unsigned long>(I.pipelines[k], "maxTotalThreadsPerThreadgroup"));
      if (!g.h) g.h = 1;
      if (!g.d) g.d = 1;
      send<void>(enc, "dispatchThreads:threadsPerThreadgroup:", t, g);
    }
    send<void>(enc, "endEncoding");
  }
  if (copies && !prog_.copies.empty()) {
    id enc = send(cb, "blitCommandEncoder");
    for (const auto& c : prog_.copies) {
      const size_t from = prog_.inputs.size() + static_cast<size_t>(c.first), to = prog_.inputs.size() + static_cast<size_t>(c.second);
      send<void>(enc, "copyFromBuffer:sourceOffset:toBuffer:destinationOffset:size:", I.buffers[from], 0UL, I.buffers[to], 0UL,
                 static_cast<unsigned long>(I.bytes[to]));
    }
    send<void>(enc, "endEncoding");
  }
  send<void>(cb, "commit");
  send<void>(cb, "waitUntilCompleted");
  if (id err = send(cb, "error")) throw Error("MetalModule: the kernels failed: " + objc::error_text(err));
  if (gpu_us) *gpu_us = (send<double>(cb, "GPUEndTime") - send<double>(cb, "GPUStartTime")) * 1e6;
}

void MetalModule::run_raw(const std::vector<const void*>& in, const std::vector<void*>& out) {
  Impl& I = *impl_;
  const size_t ni = prog_.inputs.size(), no = prog_.outputs.size();
  if (in.size() != ni || out.size() != no)
    throw Error("MetalModule: run_raw needs " + std::to_string(ni) + " inputs and " + std::to_string(no) + " outputs");
  for (size_t k = 0; k < ni; k++) if (in[k]) std::memcpy(I.data(k), in[k], I.bytes[k]);
  step();
  for (size_t k = 0; k < no; k++) {
    if (!out[k]) continue;
    size_t from = ni + k;
    for (const auto& s : I.states) if (s.second == k) from = s.first;   // (where the next run reads it)
    std::memcpy(out[k], I.data(from), I.bytes[ni + k]);
  }
}

// Runs, and a state's new value is its value.
void MetalModule::step() {
  Impl& I = *impl_;
  execute(0, prog_.kernels.size(), true, nullptr);
  for (const auto& s : I.states) std::swap(I.buffers[s.first], I.buffers[prog_.inputs.size() + s.second]);
}

size_t MetalModule::input(const std::string& name) const {
  for (size_t k = 0; k < prog_.inputs.size(); k++) if (prog_.inputs[k].name == name) return k;
  throw Error("MetalModule: no input " + name);
}

void MetalModule::fill(size_t k, const Array& a) {
  if (prog_.inputs[k].half) {
    uint16_t* h = static_cast<uint16_t*>(impl_->data(k));
    for (size_t i = 0; i < a.data.size(); i++) h[i] = half_of(static_cast<float>(a.data[i].f));
    return;
  }
  const std::vector<unsigned char> raw = raw_of(a);
  std::memcpy(impl_->data(k), raw.data(), impl_->bytes[k]);
}

void MetalModule::write(const std::string& name, const Array& value) {
  const size_t k = input(name);
  fill(k, feed_of({{name, value}}, prog_.inputs[k], "MetalModule"));
  impl_->given[k] = true;
}

Array MetalModule::read(const std::string& name) const {
  const size_t k = input(name);
  const CInput& in = prog_.inputs[k];
  if (in.half) throw Error("MetalModule: read of " + name + ", an input in 16 bits");
  return array_of(in.dtype, in.shape, static_cast<const unsigned char*>(impl_->data(k)));
}

std::vector<Array> MetalModule::run(const std::map<std::string, Array>& feeds) {
  Impl& I = *impl_;
  const size_t ni = prog_.inputs.size();
  for (size_t k = 0; k < ni; k++)
    if (!I.given[k] || feeds.count(prog_.inputs[k].name)) fill(k, feed_of(feeds, prog_.inputs[k], "MetalModule"));
  step();
  std::vector<Array> out;
  for (size_t k = 0; k < prog_.outputs.size(); k++) {
    const COutput& o = prog_.outputs[k];
    if (!I.next_value(k)) { out.push_back(array_of(o.dtype, o.shape, static_cast<const unsigned char*>(I.data(ni + k)))); continue; }
    Array a;
    a.dtype = o.dtype;
    a.shape = o.shape;
    out.push_back(a);
  }
  return out;
}

double MetalModule::time_ms(int iters) {
  std::vector<double> ts;
  for (int i = 0; i < std::max(1, iters); i++) {
    const auto t0 = std::chrono::steady_clock::now();
    execute(0, prog_.kernels.size(), true, nullptr);
    ts.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
  }
  std::sort(ts.begin(), ts.end());
  return ts[ts.size() / 2];
}

std::vector<double> MetalModule::kernel_us() {
  std::vector<double> us(prog_.kernels.size());
  for (size_t k = 0; k < us.size(); k++) execute(k, k + 1, false, &us[k]);
  return us;
}

}  // namespace nfcuop
