// A C API over the OpenCL back end for a host program that keeps its tensors on the device (a training loop in Python,
// through ctypes): a context, device buffers, and ONNX models rendered with render_opencl and run on the caller's buffers.
// Built as a shared library (tools/nfcuop_capi.sh); see docs/notes/uop-opencl.md.
//
//   void* c = nfc_ctx_open();                                   // the device of NFCUOP_OPENCL_* (ZE_AFFINITY_MASK picks the card)
//   void* m = nfc_model_new(c, onnx_bytes, n, "fp16");          // tf32 | bf16 | fp16 | fp32 (no XMX)
//   void* m = nfc_model_new2(c, onnx_bytes, n, "fp16", "w1,y16"); // the same, input w1 / output y16 in 16 bits
//   const char* info = nfc_model_info(m);                       // JSON: inputs and outputs (name, dtype, shape), in order
//   nfc_model_run(m, in_buffers, out_buffers, 0);               // cl_mem handles from nfc_alloc, in the info's order
//
// Every function returns 0 / nullptr on failure; nfc_last_error() says why (per thread, until the next failure).
#include <cstring>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "nfcuop_hir.hpp"
#include "nfcuop_opencl.hpp"
#include "nfcuop_ut.hpp"

using namespace nfcuop;

namespace {

thread_local std::string g_error;

struct Ctx {
  std::shared_ptr<OpenCLContext> cl;
};

struct Model {
  Ctx* ctx = nullptr;
  std::shared_ptr<OpenCLModule> mod;
  std::vector<int> user_in;            // program input k -> index among the caller's inputs, or -1 (an initializer)
  std::vector<void*> fixed;            // program input k -> the module's buffer of an initializer
  std::vector<std::string> in_names, out_names;
  std::string info;
  ~Model() {
    for (void* b : fixed)
      if (b) ctx->cl->free(b);
  }
};

const char* dtype_name(DType d) {
  switch (d) {
    case DType::Bool: return "bool";
    case DType::Int8: return "int8";
    case DType::Int32: return "int32";
    case DType::Int64: return "int64";
    case DType::Float32: return "float32";
    case DType::Float64: return "float64";
  }
  return "?";
}

size_t dtype_bytes(DType d) { return d == DType::Float64 || d == DType::Int64 ? 8 : d == DType::Bool || d == DType::Int8 ? 1 : 4; }

std::vector<unsigned char> raw_bytes(const Array& a) {
  const size_t sz = dtype_bytes(a.dtype);
  std::vector<unsigned char> raw(sz * a.data.size());
  for (size_t k = 0; k < a.data.size(); k++) {
    unsigned char* p = raw.data() + k * sz;
    const Scalar& s = a.data[k];
    switch (a.dtype) {
      case DType::Bool: *p = s.i ? 1 : 0; break;
      case DType::Int8: { int8_t v = static_cast<int8_t>(s.i); std::memcpy(p, &v, 1); break; }
      case DType::Int32: { int32_t v = static_cast<int32_t>(s.i); std::memcpy(p, &v, 4); break; }
      case DType::Int64: { int64_t v = s.i; std::memcpy(p, &v, 8); break; }
      case DType::Float32: { float v = static_cast<float>(s.f); std::memcpy(p, &v, 4); break; }
      case DType::Float64: { double v = s.f; std::memcpy(p, &v, 8); break; }
    }
  }
  return raw;
}

std::string json_str(const std::string& s) {
  std::string o = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') o += '\\';
    o += c;
  }
  return o + "\"";
}

template <class F>
auto guard(F f, decltype(f()) fail) -> decltype(f()) {
  try {
    return f();
  } catch (const std::exception& e) {
    g_error = e.what();
  } catch (...) {
    g_error = "unknown error";
  }
  return fail;
}

}  // namespace

extern "C" {

const char* nfc_last_error() { return g_error.c_str(); }

void* nfc_ctx_open() {
  return guard([]() -> void* {
    Ctx* c = new Ctx();
    c->cl = OpenCLContext::open();
    return c;
  }, nullptr);
}

void nfc_ctx_close(void* c) { delete static_cast<Ctx*>(c); }

const char* nfc_ctx_device(void* c) { return static_cast<Ctx*>(c)->cl->device_name().c_str(); }

void* nfc_alloc(void* c, size_t bytes) {
  return guard([&]() -> void* { return static_cast<Ctx*>(c)->cl->alloc(bytes); }, nullptr);
}

int nfc_free(void* c, void* buf) {
  return guard([&]() { static_cast<Ctx*>(c)->cl->free(buf); return 1; }, 0);
}

int nfc_write(void* c, void* buf, const void* src, size_t bytes, size_t offset) {
  return guard([&]() { static_cast<Ctx*>(c)->cl->write(buf, src, bytes, offset); return 1; }, 0);
}

int nfc_read(void* c, void* buf, void* dst, size_t bytes, size_t offset) {
  return guard([&]() { static_cast<Ctx*>(c)->cl->read(buf, dst, bytes, offset); return 1; }, 0);
}

int nfc_copy(void* c, void* src, void* dst, size_t bytes, size_t src_offset, size_t dst_offset) {
  return guard([&]() { static_cast<Ctx*>(c)->cl->copy(src, dst, bytes, src_offset, dst_offset); return 1; }, 0);
}

int nfc_copy_rect(void* c, void* src, void* dst, size_t rows, size_t row_bytes, size_t src_offset, size_t src_pitch, size_t dst_offset,
                  size_t dst_pitch) {
  return guard([&]() {
    static_cast<Ctx*>(c)->cl->copy_rect(src, dst, rows, row_bytes, src_offset, src_pitch, dst_offset, dst_pitch);
    return 1;
  }, 0);
}

// rows[i] of src (rows of row_bytes) to row i of dst from dst_offset: an embedding lookup for token ids on the host
int nfc_copy_rows(void* c, void* src, void* dst, size_t row_bytes, const int64_t* rows, size_t n, size_t dst_offset) {
  return guard([&]() {
    OpenCLContext& cl = *static_cast<Ctx*>(c)->cl;
    for (size_t i = 0; i < n; i++) cl.copy(src, dst, row_bytes, static_cast<size_t>(rows[i]) * row_bytes, dst_offset + i * row_bytes);
    return 1;
  }, 0);
}

int nfc_zero(void* c, void* buf, size_t bytes) {
  return guard([&]() { static_cast<Ctx*>(c)->cl->zero(buf, bytes); return 1; }, 0);
}

int nfc_finish(void* c) {
  return guard([&]() { static_cast<Ctx*>(c)->cl->finish(); return 1; }, 0);
}

size_t nfc_scratch_bytes(void* c) { return static_cast<Ctx*>(c)->cl->scratch_bytes(); }

int nfc_release_scratch(void* c) {
  return guard([&]() { static_cast<Ctx*>(c)->cl->release_scratch(); return 1; }, 0);
}

// The model of `onnx` (its bytes) with the matmuls' operands in `precision`. Initializers are uploaded once and bound by the
// model; the caller passes the graph inputs. `half` (nfc_model_new2; comma-separated names, or null): Float32 inputs the
// caller gives in 16 bits (fp16 for "fp16", bf16 for "bf16"), read only by the matmuls (OpenCLOptions::half_inputs), and
// outputs stored in 16 bits (OpenCLOptions::half_outputs); the info reports their dtype as float16 or bfloat16.
void* nfc_model_new2(void* c, const void* onnx, size_t len, const char* precision, const char* half_inputs) {
  return guard([&]() -> void* {
    std::unique_ptr<Model> m(new Model());
    m->ctx = static_cast<Ctx*>(c);
    std::vector<int> outs;
    hir::Graph g = hir::Graph::from_onnx(std::string(static_cast<const char*>(onnx), len), &outs);
    ut::Session s;
    hir::Lowerer lw(g, s);
    std::vector<const UOp*> roots;
    for (int o : outs) {
      roots.push_back(graph_rewrite(s.graph(), symbolic(), lw.get(o).uop()));
      m->out_names.push_back(g.value(o).name);
    }
    OpenCLOptions opt;
    const std::string pr = precision ? precision : "tf32";
    opt.xmx = pr != "fp32";
    opt.matmul = pr == "bf16" ? MatmulPrecision::BF16 : pr == "fp16" ? MatmulPrecision::FP16 : MatmulPrecision::TF32;
    if (pr != "fp32" && pr != "tf32" && pr != "bf16" && pr != "fp16") throw Error("nfc_model_new: precision is tf32, bf16, fp16 or fp32");
    for (std::string rest = half_inputs ? half_inputs : ""; !rest.empty();) {
      const size_t comma = rest.find(',');
      const std::string name = rest.substr(0, comma);
      rest = comma == std::string::npos ? "" : rest.substr(comma + 1);
      if (name.empty()) continue;
      // an output's name: stored in 16 bits (OpenCLOptions::half_outputs); any other: an input given in 16 bits
      bool out = false;
      for (size_t k = 0; k < m->out_names.size(); k++)
        if (m->out_names[k] == name) opt.half_outputs.insert(static_cast<int>(k)), out = true;
      if (!out) opt.half_inputs.insert(name);
    }
    const OpenCLProgram p = render_opencl(roots, opt);
    m->mod = OpenCLModule::build(p, m->ctx->cl);
    std::ostringstream js;
    js << "{\"inputs\": [";
    int user = 0;
    for (const CInput& in : p.inputs) {
      auto it = s.buffers().find(in.name);
      if (it != s.buffers().end()) {   // an initializer
        const std::vector<unsigned char> raw = raw_bytes(it->second);
        void* b = m->ctx->cl->alloc(raw.size());
        m->ctx->cl->write(b, raw.data(), raw.size());
        m->fixed.push_back(b);
        m->user_in.push_back(-1);
        continue;
      }
      m->fixed.push_back(nullptr);
      m->user_in.push_back(user);
      js << (user++ ? ", " : "") << "{\"name\": " << json_str(in.name) << ", \"dtype\": \""
         << (in.half == 'h' ? "float16" : in.half == 'b' ? "bfloat16" : dtype_name(in.dtype)) << "\", \"shape\": [";
      for (size_t d = 0; d < in.shape.size(); d++) js << (d ? ", " : "") << in.shape[d];
      js << "]}";
      m->in_names.push_back(in.name);
    }
    js << "], \"outputs\": [";
    for (size_t k = 0; k < p.outputs.size(); k++) {
      const COutput& o = p.outputs[k];
      js << (k ? ", " : "") << "{\"name\": " << json_str(m->out_names.at(k)) << ", \"dtype\": \""
         << (o.half == 'h' ? "float16" : o.half == 'b' ? "bfloat16" : dtype_name(o.dtype)) << "\", \"shape\": [";
      for (size_t d = 0; d < p.outputs[k].shape.size(); d++) js << (d ? ", " : "") << p.outputs[k].shape[d];
      js << "]}";
    }
    js << "], \"kernels\": " << p.kernels.size() << ", \"xmx_kernels\": " << p.xmx_kernels << ", \"arena_bytes\": " << p.arena_bytes << "}";
    m->info = js.str();
    return m.release();
  }, nullptr);
}

void* nfc_model_new(void* c, const void* onnx, size_t len, const char* precision) {
  return nfc_model_new2(c, onnx, len, precision, nullptr);
}

const char* nfc_model_info(void* m) { return static_cast<Model*>(m)->info.c_str(); }

// in: the caller's buffers for the info's inputs, out: for its outputs. `wait`: return once the kernels are done.
int nfc_model_run(void* mp, void* const* in, void* const* out, int wait) {
  return guard([&]() {
    Model& m = *static_cast<Model*>(mp);
    std::vector<void*> ib(m.user_in.size());
    for (size_t k = 0; k < ib.size(); k++) ib[k] = m.user_in[k] < 0 ? m.fixed[k] : in[m.user_in[k]];
    std::vector<void*> ob(out, out + m.out_names.size());
    m.mod->run_buffers(ib, ob, wait != 0);
    return 1;
  }, 0);
}

void nfc_model_free(void* m) { delete static_cast<Model*>(m); }

}  // extern "C"
