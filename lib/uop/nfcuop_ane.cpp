// ANEModule (nfcuop_ane.hpp): _ANEInMemoryModel of the private AppleNeuralEngine.framework, called through the Objective-C runtime.
// The order of the calls is known from the reverse engineering in github.com/maderix/ANE; the layout of the buffers is read from the
// attributes of the loaded model.
#include "nfcuop_ane.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>

#include "nfcuop_objc.hpp"
#include "nfcuop_raw.hpp"

namespace nfcuop {
namespace {

using objc::id;
using objc::send;

const unsigned kQos = 21;   // QOS_CLASS_DEFAULT

struct Surfaces {   // IOSurface.framework (public)
  id (*create)(id) = nullptr;
  int (*lock)(id, uint32_t, uint32_t*) = nullptr;
  int (*unlock)(id, uint32_t, uint32_t*) = nullptr;
  void* (*base)(id) = nullptr;
  void (*release)(id) = nullptr;
  bool ok = false;
};

const Surfaces& surfaces() {
  static const Surfaces s = [] {
    Surfaces x;
    void* h = dlopen("/System/Library/Frameworks/IOSurface.framework/IOSurface", RTLD_NOW | RTLD_GLOBAL);
    if (!h) return x;
    x.create = reinterpret_cast<id (*)(id)>(dlsym(h, "IOSurfaceCreate"));
    x.lock = reinterpret_cast<int (*)(id, uint32_t, uint32_t*)>(dlsym(h, "IOSurfaceLock"));
    x.unlock = reinterpret_cast<int (*)(id, uint32_t, uint32_t*)>(dlsym(h, "IOSurfaceUnlock"));
    x.base = reinterpret_cast<void* (*)(id)>(dlsym(h, "IOSurfaceGetBaseAddress"));
    x.release = reinterpret_cast<void (*)(id)>(dlsym(RTLD_DEFAULT, "CFRelease"));
    x.ok = x.create && x.lock && x.unlock && x.base && x.release;
    return x;
  }();
  return s;
}

bool has(const char* cls, const char* selector, bool of_class) {
  id c = objc::cls(cls);
  return c && send<bool>(c, of_class ? "respondsToSelector:" : "instancesRespondToSelector:", objc::rt().registerName(selector));
}

const char* const kRequest = "requestWithInputs:inputIndices:outputs:outputIndices:weightsBuffer:perfStats:procedureIndex:";

bool framework(std::string* why) {
  static const std::string missing = []() -> std::string {
    if (!objc::rt().ok) return "the Neural Engine is on macOS only";
    objc::Pool pool;
    if (!dlopen("/System/Library/PrivateFrameworks/AppleNeuralEngine.framework/AppleNeuralEngine", RTLD_NOW | RTLD_GLOBAL)) return "no AppleNeuralEngine.framework";
    const struct { const char *cls, *sel; bool of_class; } need[] = {
        {"_ANEInMemoryModelDescriptor", "modelWithMILText:weights:optionsPlist:", true}, {"_ANEInMemoryModel", "inMemoryModelWithDescriptor:", true},
        {"_ANEInMemoryModel", "localModelPath", false}, {"_ANEInMemoryModel", "compileWithQoS:options:error:", false},
        {"_ANEInMemoryModel", "loadWithQoS:options:error:", false}, {"_ANEInMemoryModel", "modelAttributes", false},
        {"_ANEInMemoryModel", "evaluateWithQoS:options:request:error:", false}, {"_ANEInMemoryModel", "unloadWithQoS:error:", false},
        {"_ANEInMemoryModel", "purgeCompiledModel", false}, {"_ANEIOSurfaceObject", "objectWithIOSurface:", true}, {"_ANERequest", kRequest, true},
        {"_ANEDeviceInfo", "hasANE", true}};
    for (const auto& n : need)
      if (!has(n.cls, n.sel, n.of_class)) return std::string("this macOS has no [") + n.cls + " " + n.sel + "]";
    if (!surfaces().ok) return "no IOSurface";
    if (!send<bool>(objc::cls("_ANEDeviceInfo"), "hasANE")) return "no Neural Engine here";
    return "";
  }();
  if (why) *why = missing;
  return missing.empty();
}

id data_of(const std::string& s) {
  return send(objc::cls("NSData"), "dataWithBytes:length:", static_cast<const void*>(s.data()), static_cast<unsigned long>(s.size()));
}
id number(long v) { return send(objc::cls("NSNumber"), "numberWithLong:", v); }
id dictionary() { return send(objc::cls("NSMutableDictionary"), "dictionary"); }
void put(id dict, const std::string& key, id v) { send<void>(dict, "setObject:forKey:", v, objc::str(key)); }
id get(id dict, const char* key) { return dict ? send(dict, "objectForKey:", objc::str(key)) : nullptr; }
unsigned long count(id array) { return array ? send<unsigned long>(array, "count") : 0; }
id at(id array, unsigned long k) { return send(array, "objectAtIndex:", k); }

// A buffer of the program: a surface, and the layout the compiler gave it: [batch, depth, channel, height, width], the order of the axes
// of a tensor of 5, with a stride in bytes for each.
struct Buffer {
  id surface = nullptr;
  int64_t dims[5], strides[5];
  long symbol = 0;   // its index among the model's inputs or outputs
  bool half = false;   // Float16 elements
};

}  // namespace

bool ane_available(std::string* why) { return framework(why); }

struct ANEModule::Impl {
  std::string dir;   // the model's files, where the framework wants them
  id model = nullptr, request = nullptr;
  bool loaded = false, compiled = false;
  std::vector<Buffer> in, out;
  bool ran = false;
  ~Impl() {
    objc::Pool pool;
    id err = nullptr;
    objc::release(request);
    if (loaded) send<bool>(model, "unloadWithQoS:error:", kQos, &err);
    if (compiled) send<void>(model, "purgeCompiledModel");
    objc::release(model);
    for (auto* v : {&in, &out})
      for (const Buffer& b : *v)
        if (b.surface) surfaces().release(b.surface);
    objc::remove_tree(dir);
  }
  // The live input or output `name` of the loaded model, for a tensor of `shape`: Int32, or Float32 or Float16 as the program declares it.
  Buffer buffer(id attributes, bool input, const std::string& name, const Shape& shape, DType dt) {
    Buffer b;
    const id symbols = get(get(attributes, "ANEFModelDescription"), input ? "kANEFModelInputSymbolsArrayKey" : "kANEFModelOutputSymbolsArrayKey");
    b.symbol = -1;
    for (unsigned long k = 0; k < count(symbols); k++)
      if (objc::text(at(symbols, k)) == name) b.symbol = static_cast<long>(k);
    const id nets = get(attributes, "NetworkStatusList");
    const id list = count(nets) == 1 ? get(at(nets, 0), input ? "LiveInputList" : "LiveOutputList") : nullptr;
    for (unsigned long k = 0; k < count(list); k++) {
      const id e = at(list, k);
      if (objc::text(get(e, "Symbol")) != name) continue;
      auto num = [&](const char* key) { const id v = get(e, key); return v ? static_cast<int64_t>(send<long>(v, "longValue")) : 0; };
      const char* const dim[5] = {"Batches", "Depth", "Channels", "Height", "Width"};
      const char* const stride[4] = {"BatchStride", "DepthStride", "PlaneStride", "RowStride"};
      int64_t n = 1, bytes = 0;
      for (int d = 0; d < 5; d++) n *= b.dims[d] = num(dim[d]);
      for (int d = 0; d < 4; d++) b.strides[d] = num(stride[d]);
      const std::string type = objc::text(get(e, "Type"));
      b.half = dt != DType::Int32 && type == "Float16";
      b.strides[4] = b.half ? 2 : 4;
      for (int d = 0; d < 5; d++) bytes += (b.dims[d] - 1) * b.strides[d];
      bytes = std::max(bytes + b.strides[4], b.dims[0] * b.strides[0]);
      if (b.symbol < 0 || n != numel(shape) || num("Interleave") != 1 || (!b.half && type != (dt == DType::Float32 ? "Float32" : "Int32")))
        throw Error("ANEModule: " + name + " has a layout that is not known: " + objc::text(send(e, "description")));
      id props = dictionary();
      put(props, "IOSurfaceWidth", number(static_cast<long>(bytes)));
      put(props, "IOSurfaceHeight", number(1));
      put(props, "IOSurfaceBytesPerElement", number(1));
      put(props, "IOSurfaceBytesPerRow", number(static_cast<long>(bytes)));
      put(props, "IOSurfaceAllocSize", number(static_cast<long>(bytes)));
      put(props, "IOSurfacePixelFormat", number(0));
      b.surface = surfaces().create(props);
      if (!b.surface) throw Error("ANEModule: no surface of " + std::to_string(bytes) + " bytes");
      return b;
    }
    throw Error("ANEModule: the loaded model has no " + name);
  }
  // Between row-major elements and a buffer, a row at a time.
  static void copy(const Buffer& b, unsigned char* raw, bool to_surface) {
    const uint32_t mode = to_surface ? 0 : 1;   // kIOSurfaceLockReadOnly
    surfaces().lock(b.surface, mode, nullptr);
    unsigned char* base = static_cast<unsigned char*>(surfaces().base(b.surface));
    const size_t row = static_cast<size_t>(b.dims[4] * b.strides[4]);
    for (int64_t n = 0; n < b.dims[0]; n++)
      for (int64_t c = 0; c < b.dims[1]; c++)
        for (int64_t d = 0; d < b.dims[2]; d++)
          for (int64_t h = 0; h < b.dims[3]; h++, raw += row) {
            unsigned char* p = base + n * b.strides[0] + c * b.strides[1] + d * b.strides[2] + h * b.strides[3];
            if (to_surface) std::memcpy(p, raw, row);
            else std::memcpy(raw, p, row);
          }
    surfaces().unlock(b.surface, mode, nullptr);
  }
};

ANEModule::ANEModule() = default;
ANEModule::~ANEModule() = default;

std::shared_ptr<ANEModule> ANEModule::build(const CoreMLProgram& p) {
  std::string why;
  if (!framework(&why)) throw Error("ANEModule: " + why);
  if (!p.half) throw Error("ANEModule: the program needs Float32 or Bool inputs or outputs, rendered with CoreMLOptions::ane");
  objc::Pool pool;
  std::shared_ptr<ANEModule> m(new ANEModule());
  m->prog_ = p;
  m->impl_.reset(new Impl());
  Impl& I = *m->impl_;
  // The framework names the model's folder and its compiled form after a hash of the program. A stamp makes each module's its own, so
  // that two modules of one program, or what a killed process left, do not meet.
  static std::atomic<unsigned> built{0};
  std::string text = p.text;
  const size_t body = text.find("\n{");
  if (body == std::string::npos) throw Error("ANEModule: not a program of render_coreml");
  text.insert(body, "\n[buildInfo = dict<tensor<string, []>, tensor<string, []>>({{\"nfcuop\", \"" + std::to_string(getpid()) + "-" + std::to_string(built++) + "-" +
                        std::to_string(std::chrono::system_clock::now().time_since_epoch().count()) + "\"}})]");
  id weights = dictionary(), err = nullptr;
  if (!p.weights.empty()) {
    id w = dictionary();
    put(w, "offset", number(0));
    put(w, "data", data_of(p.weights));
    put(weights, "@model_path/weights/weight.bin", w);
  }
  id desc = send(objc::cls("_ANEInMemoryModelDescriptor"), "modelWithMILText:weights:optionsPlist:", data_of(text), weights, static_cast<id>(nullptr));
  if (!desc) throw Error("ANEModule: the framework does not take the program:\n" + p.text);
  I.model = objc::retain(send(objc::cls("_ANEInMemoryModel"), "inMemoryModelWithDescriptor:", desc));
  if (!I.model) throw Error("ANEModule: no model");
  // The compiler reads the program from files at the model's path; the framework does not write them all itself.
  const std::string dir = objc::text(send(I.model, "localModelPath"));
  if (dir.empty()) throw Error("ANEModule: the model has no path");
  if (mkdir(dir.c_str(), 0700) != 0)
    throw Error("ANEModule: cannot make " + dir);
  I.dir = dir;
  mkdir((dir + "/weights").c_str(), 0700);
  objc::write_file(dir + "/model.mil", text);
  if (!p.weights.empty()) objc::write_file(dir + "/weights/weight.bin", p.weights);
  id none = dictionary();
  if (!send<bool>(I.model, "compileWithQoS:options:error:", kQos, none, &err))
    throw Error("ANEModule: the ANE's compiler refuses the program: " + objc::text(send(err, "description")) + "\n" + p.text);
  I.compiled = true;
  err = nullptr;
  if (!send<bool>(I.model, "loadWithQoS:options:error:", kQos, none, &err))
    throw Error("ANEModule: the model does not load: " + objc::text(send(err, "description")));
  I.loaded = true;
  const id attributes = send(I.model, "modelAttributes");
  id lists[4];   // surfaces and indices, of the inputs and of the outputs
  for (id& l : lists) l = send(objc::cls("NSMutableArray"), "array");
  auto add = [&](int which, const Buffer& b) {
    send<void>(lists[which], "addObject:", send(objc::cls("_ANEIOSurfaceObject"), "objectWithIOSurface:", b.surface));
    send<void>(lists[which + 1], "addObject:", number(b.symbol));
  };
  for (size_t k = 0; k < p.inputs.size(); k++) {
    I.in.push_back(I.buffer(attributes, true, "in" + std::to_string(k), p.inputs[k].shape, p.inputs[k].dtype));
    add(0, I.in.back());
  }
  for (size_t k = 0; k < p.outputs.size(); k++) {
    if (p.features[k] != static_cast<int>(I.out.size())) continue;   // an output given before
    I.out.push_back(I.buffer(attributes, false, "out" + std::to_string(I.out.size()) + "@output", p.outputs[k].shape, p.outputs[k].dtype));
    add(2, I.out.back());
  }
  I.request = objc::retain(send(objc::cls("_ANERequest"), kRequest, lists[0], lists[1], lists[2], lists[3], static_cast<id>(nullptr), static_cast<id>(nullptr), number(0)));
  if (!I.request) throw Error("ANEModule: no request");
  return m;
}

void ANEModule::evaluate() {
  objc::Pool pool;
  id err = nullptr;
  if (!send<bool>(impl_->model, "evaluateWithQoS:options:request:error:", kQos, dictionary(), impl_->request, &err))
    throw Error("ANEModule: the program failed: " + (err ? objc::text(send(err, "description")) : std::string("no reason given")));
}

std::vector<Array> ANEModule::run(const std::map<std::string, Array>& feeds) {
  Impl& I = *impl_;
  for (size_t k = 0; k < prog_.inputs.size(); k++) {
    Array a = feed_of(feeds, prog_.inputs[k], "ANEModule");
    if (a.dtype == DType::Bool) {
      a.dtype = I.in[k].half ? DType::Float32 : DType::Int32;
      if (I.in[k].half)
        for (Scalar& v : a.data) v = Scalar::from_double(DType::Float32, v.i ? 1 : 0);
    }
    std::vector<unsigned char> raw = raw_of(a);
    if (I.in[k].half) {   // in place: the halves are behind the floats
      for (size_t j = 0; j < a.data.size(); j++) {
        float f;
        std::memcpy(&f, raw.data() + 4 * j, 4);
        const uint16_t h = half_of(f);
        std::memcpy(raw.data() + 2 * j, &h, 2);
      }
    }
    Impl::copy(I.in[k], raw.data(), true);
  }
  evaluate();
  I.ran = true;
  std::vector<Array> out;
  for (size_t k = 0; k < prog_.outputs.size(); k++) {
    const COutput& o = prog_.outputs[k];
    const Buffer& from = I.out[static_cast<size_t>(prog_.features[k])];
    std::vector<unsigned char> raw(static_cast<size_t>(numel(o.shape)) * 4);
    Impl::copy(from, raw.data(), false);
    if (from.half)
      for (size_t j = raw.size() / 4; j-- > 0;) {
        uint16_t h;
        std::memcpy(&h, raw.data() + 2 * j, 2);
        const float f = float_of_half(h);
        std::memcpy(raw.data() + 4 * j, &f, 4);
      }
    Array a = array_of(from.half ? DType::Float32 : o.dtype == DType::Bool ? DType::Int32 : o.dtype, o.shape, raw.data());
    if (o.dtype == DType::Bool) {
      a.dtype = DType::Bool;
      for (Scalar& v : a.data) v = Scalar::from_int(DType::Bool, from.half ? v.f != 0 : v.i != 0);
    }
    out.push_back(std::move(a));
  }
  return out;
}

double ANEModule::time_ms(int iters) {
  if (!impl_->ran) throw Error("ANEModule: time_ms needs a run first");
  std::vector<double> ts;
  for (int i = 0; i < std::max(1, iters); i++) {
    const auto t0 = std::chrono::steady_clock::now();
    evaluate();
    ts.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
  }
  std::sort(ts.begin(), ts.end());
  return ts[ts.size() / 2];
}

}  // namespace nfcuop
