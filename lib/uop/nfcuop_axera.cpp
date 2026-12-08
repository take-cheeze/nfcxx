// nfcuop Axera AX650 NPU lowering. See nfcuop_axera.hpp.
#include "nfcuop_axera.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

#include "nfcuop_arena.hpp"

namespace nfcuop {

namespace {

int64_t dtype_bytes(DType d) {
  switch (d) {
    case DType::Bool:
    case DType::Int8: return 1;
    case DType::Int32: case DType::Float32: return 4;
    case DType::Int64: case DType::Float64: return 8;
  }
  return 8;
}

int onnx_elem_type(DType d) {
  switch (d) {
    case DType::Float32: return 1;   // FLOAT
    case DType::Int8: return 3;      // INT8
    case DType::Int32: return 6;     // INT32
    case DType::Int64: return 7;     // INT64
    case DType::Bool: return 9;      // BOOL
    case DType::Float64: return 11;  // DOUBLE
  }
  return 0;
}

std::string json_escape(const std::string& s) {
  std::string out = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') out.push_back('\\');
    out.push_back(c);
  }
  out.push_back('"');
  return out;
}

std::string classify_axera_chain(const UOp* u, const std::unordered_set<const UOp*>& real) {
  switch (u->op) {
    case Op::Neg: return "Neg";
    case Op::Sqrt: return "Sqrt";
    case Op::Add: return "Add";
    case Op::Sub: return "Sub";
    case Op::Mul: return "Mul";
    case Op::FDiv: return "Div";
    case Op::Max:
      // Relu is represented as Max(x, 0) or Max(0, x).
      for (const UOp* s : u->src) {
        if (s->op == Op::Const && s->value.as_double() == 0.0) return "Relu";
      }
      return "Max";
    case Op::CmpLt: return "Less";
    case Op::ReduceSum:
      if (u->src[0]->op == Op::Mul && !real.count(u->src[0])) return "MatMul";
      return "ReduceSum";
    case Op::ReduceMax: return "ReduceMax";
    case Op::Reshape: return "Reshape";
    case Op::Permute: return "Transpose";
    case Op::Shrink: return "Slice";
    case Op::Pad: return "Pad";
    case Op::Flip: return "Flip";
    case Op::Cast: return "Cast";
    case Op::Where: return "Where";
    default:
      throw Error(std::string("plan_axera: unsupported op ") + name(u->op));
  }
}

void validate_static_shape(const Shape& s, const std::string& what) {
  if (s.empty()) throw Error("plan_axera: scalar/empty shape unsupported for " + what);
  for (int64_t d : s) {
    if (d <= 0) throw Error("plan_axera: non-positive dim for " + what);
  }
}

// Reproduces CPython 3's `list(set(values))` iteration order for non-negative uint64 keys.
std::vector<uint32_t> cpython_set_order(const std::vector<uint64_t>& values) {
  struct Slot {
    bool active = false;
    uint64_t key = 0;
  };
  size_t cap = 8;
  std::vector<Slot> tab(cap);
  size_t used = 0;

  auto insert_into = [](std::vector<Slot>& t, size_t mask, uint64_t key) -> bool {
    size_t i = static_cast<size_t>(key) & mask;
    uint64_t perturb = key;
    while (true) {
      if (!t[i].active) {
        t[i].active = true;
        t[i].key = key;
        return true;
      }
      if (t[i].key == key) return false;
      // CPython LINEAR_PROBES = 9 when i + 9 <= mask
      if (i + 9 <= mask) {
        for (size_t j = 1; j <= 9; j++) {
          if (!t[i + j].active) {
            t[i + j].active = true;
            t[i + j].key = key;
            return true;
          }
          if (t[i + j].key == key) return false;
        }
      }
      perturb >>= 5;
      i = static_cast<size_t>((i * 5 + 1 + perturb) & mask);
    }
  };

  for (uint64_t key : values) {
    if (insert_into(tab, cap - 1, key)) used++;
    if (used * 5 >= cap * 3) {
      size_t new_cap = cap;
      size_t target = used > 50000 ? used * 2 : used * 4;
      while (new_cap <= target) new_cap <<= 1;
      std::vector<Slot> next(new_cap);
      for (const Slot& sl : tab) {
        if (sl.active) insert_into(next, new_cap - 1, sl.key);
      }
      tab = std::move(next);
      cap = new_cap;
    }
  }

  std::vector<uint32_t> out;
  out.reserve(used);
  for (const Slot& sl : tab) {
    if (sl.active) out.push_back(static_cast<uint32_t>(sl.key));
  }
  return out;
}

uint16_t round_half_to_even_u16(double x) {
  double r = std::nearbyint(x);
  int64_t v = static_cast<int64_t>(r);
  return static_cast<uint16_t>(v & 0xFFFF);
}

void push_u16_le(std::vector<uint8_t>& out, uint16_t v) {
  out.push_back(static_cast<uint8_t>(v & 0xFF));
  out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
}

void push_u32_le(std::vector<uint8_t>& out, uint32_t v) {
  out.push_back(static_cast<uint8_t>(v & 0xFF));
  out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
  out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
  out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
}

void push_f32_le(std::vector<uint8_t>& out, float v) {
  uint32_t bits = 0;
  std::memcpy(&bits, &v, 4);
  push_u32_le(out, bits);
}

}  // namespace

std::string AxeraSchedule::to_json() const {
  std::ostringstream o;
  auto emit_bufs = [&](const std::vector<AxeraBufferSpec>& bufs) {
    o << "[";
    for (size_t i = 0; i < bufs.size(); i++) {
      if (i > 0) o << ", ";
      o << "{\"name\": " << json_escape(bufs[i].name) << ", \"shape\": [";
      for (size_t j = 0; j < bufs[i].shape.size(); j++) {
        if (j > 0) o << ", ";
        o << bufs[i].shape[j];
      }
      o << "], \"elem_type\": " << onnx_elem_type(bufs[i].dtype)
        << ", \"kind\": " << json_escape(bufs[i].kind)
        << ", \"nbytes\": " << bufs[i].nbytes << "}";
    }
    o << "]";
  };

  o << "{";
  o << "\"schema_version\": 1, ";
  o << "\"inputs\": ";
  emit_bufs(inputs);
  o << ", \"outputs\": ";
  emit_bufs(outputs);
  o << ", \"kernels\": [";
  for (size_t i = 0; i < kernels.size(); i++) {
    if (i > 0) o << ", ";
    o << "{\"name\": " << json_escape(kernels[i].name)
      << ", \"chain\": " << json_escape(kernels[i].chain)
      << ", \"inputs\": [";
    for (size_t j = 0; j < kernels[i].inputs.size(); j++) {
      if (j > 0) o << ", ";
      o << json_escape(kernels[i].inputs[j]);
    }
    o << "], \"output\": " << json_escape(kernels[i].output)
      << ", \"template\": " << json_escape(kernels[i].template_kind) << "}";
  }
  o << "], \"dependencies\": [";
  for (size_t i = 0; i < dependencies.size(); i++) {
    if (i > 0) o << ", ";
    o << "[" << json_escape(dependencies[i].first) << ", " << json_escape(dependencies[i].second) << "]";
  }
  o << "], \"allocations\": [";
  for (size_t i = 0; i < allocations.size(); i++) {
    if (i > 0) o << ", ";
    o << "{\"name\": " << json_escape(allocations[i].name)
      << ", \"offset\": " << allocations[i].offset
      << ", \"nbytes\": " << allocations[i].nbytes
      << ", \"first_kernel\": " << allocations[i].first_kernel
      << ", \"last_kernel\": " << allocations[i].last_kernel << "}";
  }
  o << "], \"memory_size\": " << memory_size << "}";
  return o.str();
}

AxeraSchedule plan_axera(const std::vector<const UOp*>& roots) {
  if (roots.empty()) throw Error("plan_axera: no outputs");

  std::vector<const UOp*> order;
  std::unordered_set<const UOp*> seen;
  for (const UOp* r : roots) {
    for (const UOp* u : toposort(r)) {
      if (seen.insert(u).second) order.push_back(u);
    }
  }

  std::unordered_map<const UOp*, int> uses;
  for (const UOp* u : order) {
    for (const UOp* s : u->src) uses[s]++;
  }
  std::unordered_set<const UOp*> is_root(roots.begin(), roots.end());
  for (const UOp* r : roots) uses[r]++;

  // Validate Vars and collect inputs.
  std::map<std::string, const UOp*> vars;
  for (const UOp* u : order) {
    if (u->op == Op::Var) {
      validate_static_shape(u->shape, "Var " + u->name);
      auto it = vars.find(u->name);
      if (it != vars.end() && it->second != u)
        throw Error("plan_axera: two variables named " + u->name + " differ in dtype or shape");
      vars[u->name] = u;
    }
  }

  // Materialize roots, reductions, movement ops (except fused Mul into ReduceSum), and multi-use ops.
  std::unordered_set<const UOp*> real;
  for (const UOp* u : order) {
    if (u->op == Op::Const || u->op == Op::Var) continue;
    if (is_root.count(u) || is_reduce(u->op) || is_movement(u->op) || uses[u] > 1) {
      real.insert(u);
    } else if (u->op == Op::Add || u->op == Op::Sub || u->op == Op::Mul || u->op == Op::FDiv) {
      // Binary ops stay materialized unless consumed directly as Mul inside ReduceSum (MatMul).
      bool fused_into_matmul = false;
      if (u->op == Op::Mul && uses[u] == 1) {
        for (const UOp* cand : order) {
          if (cand->op == Op::ReduceSum && cand->src[0] == u) fused_into_matmul = true;
        }
      }
      if (!fused_into_matmul) real.insert(u);
    } else {
      real.insert(u);
    }
  }

  AxeraSchedule sched;
  std::unordered_map<const UOp*, std::string> tensor_name;
  std::unordered_map<std::string, AxeraBufferSpec> buffers;
  std::unordered_set<std::string> input_names, output_names;

  for (const auto& kv : vars) {
    const UOp* v = kv.second;
    int64_t nb = numel(v->shape) * dtype_bytes(v->dtype);
    AxeraBufferSpec bs{kv.first, v->shape, v->dtype, "input", nb};
    sched.inputs.push_back(bs);
    buffers[kv.first] = bs;
    input_names.insert(kv.first);
    tensor_name[v] = kv.first;
  }

  int t_idx = 0;
  for (size_t i = 0; i < roots.size(); i++) {
    const UOp* r = roots[i];
    validate_static_shape(r->shape, "output");
    std::string oname = "out_" + std::to_string(i);
    int64_t nb = numel(r->shape) * dtype_bytes(r->dtype);
    AxeraBufferSpec bs{oname, r->shape, r->dtype, "output", nb};
    sched.outputs.push_back(bs);
    if (!tensor_name.count(r)) {
      tensor_name[r] = oname;
      buffers[oname] = bs;
      output_names.insert(oname);
    }
  }

  for (const UOp* u : order) {
    if (!real.count(u) || tensor_name.count(u)) continue;
    validate_static_shape(u->shape, name(u->op));
    std::string nm = "t_" + std::to_string(t_idx++);
    int64_t nb = numel(u->shape) * dtype_bytes(u->dtype);
    tensor_name[u] = nm;
    buffers[nm] = AxeraBufferSpec{nm, u->shape, u->dtype, "intermediate", nb};
  }

  // Emit KernelSpecs in topological order.
  std::unordered_map<std::string, std::string> producer_kernel;
  int k_idx = 0;
  for (const UOp* u : order) {
    if (!real.count(u)) continue;
    validate_static_shape(u->shape, name(u->op));
    std::string chain = classify_axera_chain(u, real);

    // Enforce AX650 two-live-input constraint on binary ops (Add/Sub/Mul/Div).
    if (chain == "Add" || chain == "Sub" || chain == "Mul" || chain == "Div") {
      if (u->src[0]->op == Op::Const || u->src[1]->op == Op::Const)
        throw Error("plan_axera: " + chain + " requires two live inputs (constant operand refused)");
      if (u->src[0]->shape != u->src[1]->shape)
        throw Error("plan_axera: " + chain + " requires matching input shapes (broadcast refused)");
    }

    std::vector<std::string> k_inputs;
    auto collect_input = [&](const UOp* s) {
      if (s->op == Op::Const) return;
      if (tensor_name.count(s)) k_inputs.push_back(tensor_name.at(s));
    };
    if (chain == "MatMul") {
      collect_input(u->src[0]->src[0]);
      collect_input(u->src[0]->src[1]);
    } else {
      for (const UOp* s : u->src) collect_input(s);
    }

    std::string kname = "k_" + std::to_string(k_idx++) + "_" + chain;
    std::string out_name = tensor_name.at(u);
    sched.kernels.push_back(AxeraKernelSpec{kname, chain, k_inputs, out_name, chain});

    for (const std::string& in_nm : k_inputs) {
      auto pit = producer_kernel.find(in_nm);
      if (pit != producer_kernel.end()) sched.dependencies.emplace_back(pit->second, kname);
    }
    producer_kernel[out_name] = kname;
  }

  // Compute 64-byte aligned arena allocations using kernel lifetimes (matching schedule_ir.py).
  std::unordered_map<std::string, int> prod_idx;
  std::unordered_map<std::string, std::vector<int>> use_idx;
  for (int i = 0; i < static_cast<int>(sched.kernels.size()); i++) {
    prod_idx[sched.kernels[i].output] = i;
    for (const std::string& in_nm : sched.kernels[i].inputs) use_idx[in_nm].push_back(i);
  }

  std::vector<ArenaTensor> to_place;
  std::map<std::string, std::pair<int, int>> lifetimes;
  for (const auto& kv : buffers) {
    const std::string& nm = kv.first;
    const AxeraBufferSpec& bs = kv.second;
    int first = 0, last = 0;
    if (input_names.count(nm)) {
      first = 0;
      last = use_idx[nm].empty() ? 0 : use_idx[nm].back();
    } else if (prod_idx.count(nm)) {
      first = prod_idx[nm];
      last = output_names.count(nm)
                 ? std::max(0, static_cast<int>(sched.kernels.size()) - 1)
                 : (use_idx[nm].empty() ? first : use_idx[nm].back());
    } else {
      continue;
    }
    int64_t aligned = ((bs.nbytes + 63) / 64) * 64;
    if (aligned < 1) aligned = 64;
    to_place.push_back(ArenaTensor{nm, aligned, first, last});
    lifetimes[nm] = {first, last};
  }

  ArenaPlan ap = plan_arena(to_place, 64);
  sched.memory_size = ap.arena_bytes;
  for (const ArenaTensor& at : to_place) {
    sched.allocations.push_back(AxeraAllocation{at.name, ap.offsets.at(at.name), at.size, at.start, at.end});
  }
  return sched;
}

std::vector<uint8_t> axera_codes_of(const float* weights, int64_t count, int64_t out_channels) {
  if (out_channels <= 0 || count < 0 || count % out_channels != 0)
    throw Error("axera_codes_of: invalid count/out_channels");
  const int64_t inner = count / out_channels;
  std::vector<uint8_t> out(static_cast<size_t>(count));
  for (int64_t c = 0; c < out_channels; c++) {
    float peak = 0.0f;
    for (int64_t j = 0; j < inner; j++) {
      peak = std::max(peak, std::fabs(weights[c * inner + j]));
    }
    double step = (peak == 0.0f) ? 1.0 : (static_cast<double>(peak) / 127.5);
    for (int64_t j = 0; j < inner; j++) {
      double q = std::nearbyint(static_cast<double>(weights[c * inner + j]) / step);
      q = std::max(-128.0, std::min(127.0, q)) + 128.0;
      out[static_cast<size_t>(c * inner + j)] = static_cast<uint8_t>(q);
    }
  }
  return out;
}

std::vector<uint8_t> axera_llm_codes_of(const float* weights, int64_t rows, int64_t cols) {
  if (rows <= 0 || cols <= 0) throw Error("axera_llm_codes_of: invalid shape");
  std::vector<uint8_t> out(static_cast<size_t>(rows * cols));
  for (int64_t r = 0; r < rows; r++) {
    int64_t argmax = 0;
    float best_abs = std::fabs(weights[r * cols]);
    for (int64_t c = 1; c < cols; c++) {
      float a = std::fabs(weights[r * cols + c]);
      if (a > best_abs) {
        best_abs = a;
        argmax = c;
      }
    }
    float peak = weights[r * cols + argmax];
    float scale = -peak / 128.0f;
    for (int64_t c = 0; c < cols; c++) {
      float q = std::floor(weights[r * cols + c] / scale + 0.5f) + 128.0f;
      q = std::max(0.0f, std::min(255.0f, q));
      out[static_cast<size_t>(r * cols + c)] = static_cast<uint8_t>(q);
    }
  }
  return out;
}

std::vector<uint32_t> axera_relu_tile_words(const Shape& nchw, int elem_bytes) {
  if (nchw.size() != 4) throw Error("axera_relu_tile_words: only decoded for rank-4 NCHW tensors");
  const int64_t n = nchw[0], c = nchw[1], h = nchw[2], w = nchw[3];
  if (n <= 0 || c <= 0 || h <= 0 || w <= 0) throw Error("axera_relu_tile_words: non-positive dim");
  if (c == 1) throw Error("axera_relu_tile_words: C=1 tensors fold a different axis; not decoded");
  if (n > 1 && (n & (n - 1)) != 0) throw Error("axera_relu_tile_words: batch is not a power of two");

  const int64_t total_bytes = n * c * h * w * elem_bytes;
  if (total_bytes <= 262144) return std::vector<uint32_t>(10, 0);

  const int64_t length = n * c;
  const int64_t row = h * w;
  int64_t entries = 4;
  int64_t chunk = 0;
  while (true) {
    chunk = (length + entries - 1) / entries;
    if (chunk * row * elem_bytes <= 524288 || entries >= length) break;
    entries *= 2;
  }
  if (length % entries != 0)
    throw Error("axera_relu_tile_words: N*C does not divide evenly by required entry count");

  const uint64_t stride = static_cast<uint64_t>(chunk * row * elem_bytes);
  std::vector<uint64_t> keys;
  keys.reserve(static_cast<size_t>(entries));
  for (int64_t k = 0; k < entries; k++) keys.push_back(static_cast<uint64_t>(k) * stride);
  std::vector<uint32_t> offsets = cpython_set_order(keys);
  std::vector<uint32_t> out;
  out.reserve(offsets.size() * 10);
  for (int rep = 0; rep < 10; rep++) out.insert(out.end(), offsets.begin(), offsets.end());
  return out;
}

std::vector<uint8_t> axera_elementwise_two_input_params(
    const std::string& op, const Shape& nchw, float x_scale, float z_scale, float y_scale, int elem_bytes) {
  const bool is_add_sub = (op == "Add" || op == "Sub");
  const bool is_mul_div = (op == "Mul" || op == "Div");
  if (!is_add_sub && !is_mul_div)
    throw Error("axera_elementwise_two_input_params: unknown op " + op);
  if (nchw.size() != 4) throw Error("axera_elementwise_two_input_params: only decoded for rank-4 NCHW tensors");
  if (nchw[0] * nchw[1] >= 2048)
    throw Error("axera_elementwise_two_input_params: N*C >= 2048 splits into undecoded read/write mix");

  std::vector<uint8_t> out;
  if (is_add_sub) {
    uint16_t qx = round_half_to_even_u16(static_cast<double>(x_scale) / static_cast<double>(y_scale) * 32768.0);
    uint16_t qz = round_half_to_even_u16(static_cast<double>(z_scale) / static_cast<double>(y_scale) * 32768.0);
    push_u16_le(out, qx);
    if (qx != qz) push_u16_le(out, qz);
  }
  std::vector<uint32_t> relu = axera_relu_tile_words(nchw, elem_bytes);
  const size_t entries = relu.size() / 10;
  for (int rep = 0; rep < 15; rep++) {
    for (size_t i = 0; i < entries; i++) push_u32_le(out, relu[i]);
  }
  return out;
}

std::vector<uint8_t> axera_elementwise_teng_floats(const std::string& op, float x_scale, float y_scale) {
  if (!(x_scale > 0.0f && std::isfinite(x_scale)))
    throw Error("axera_elementwise_teng_floats: x_scale must be positive finite");
  std::vector<uint8_t> out;
  if (op == "Relu") {
    push_f32_le(out, 1.0f / x_scale);
    push_f32_le(out, x_scale);
    return out;
  }
  if (op == "Sqrt") {
    if (!(y_scale > 0.0f && std::isfinite(y_scale)))
      throw Error("axera_elementwise_teng_floats: y_scale must be positive finite");
    push_f32_le(out, 1.0f / x_scale);
    push_f32_le(out, x_scale);
    if (x_scale != y_scale) push_f32_le(out, y_scale);
    return out;
  }
  throw Error("axera_elementwise_teng_floats: unsupported op " + op);
}

std::vector<uint32_t> axera_transpose_tile_words(int64_t r, int64_t c, int elem_bytes) {
  if (r <= 0 || c <= 0 || elem_bytes <= 0) throw Error("axera_transpose_tile_words: non-positive dimension");
  if (elem_bytes * r * c <= 65536) return std::vector<uint32_t>(10, 0);

  if (c % 8 != 0) {
    if (elem_bytes != 4) throw Error("axera_transpose_tile_words: R-tiled plan is only validated for 4-byte elements");
    if (r % 8 != 0 || c <= 8 || c > 644)
      throw Error("axera_transpose_tile_words: R-tiled plan is only validated for R % 8 == 0 and 8 < C <= 644");
    int64_t tr = std::max<int64_t>(8, ((r / 4) / 8) * 8);
    if (tr * c > 15680) throw Error("axera_transpose_tile_words: row tile too large");
    int64_t k = (r + tr - 1) / tr;
    std::vector<uint64_t> src, dst;
    for (int64_t i = 0; i < k; i++) {
      src.push_back(static_cast<uint64_t>(i * tr * 4 * c));
      dst.push_back(static_cast<uint64_t>(i * tr * 4));
    }
    auto so = cpython_set_order(src), dso = cpython_set_order(dst);
    std::vector<uint32_t> out;
    out.reserve((so.size() + dso.size()) * 5);
    for (int rep = 0; rep < 5; rep++) {
      out.insert(out.end(), so.begin(), so.end());
      out.insert(out.end(), dso.begin(), dso.end());
    }
    return out;
  }

  // C-tiled plan: element size rounded up to a power of two.
  int64_t pad = 1;
  while (pad < elem_bytes) pad <<= 1;
  int64_t tc = std::max<int64_t>(8, ((c / 4) / 8) * 8);
  int64_t k = 0, m = 1;
  if (r * tc * pad <= 131072) {
    k = (c + tc - 1) / tc;
    m = 1;
  } else {
    if (c < 32 || (c & (c - 1)) != 0)
      throw Error("axera_transpose_tile_words: multi-chunk plans only validated for C power of two >= 32");
    bool found = false;
    while (!found) {
      for (int64_t cand_m = 1; cand_m <= 3; cand_m++) {
        int64_t rr = (r + cand_m - 1) / cand_m;
        if (rr * tc * pad <= 131072) {
          k = c / tc;
          m = cand_m;
          found = true;
          break;
        }
      }
      if (!found) {
        if (tc == 8) throw Error("axera_transpose_tile_words: more than three row chunks not decoded");
        tc /= 2;
      }
    }
  }
  if (elem_bytes != 4 && m > 1)
    throw Error("axera_transpose_tile_words: row chunking not validated for elements other than 4 bytes");
  int64_t rr = (r + m - 1) / m;
  std::vector<uint64_t> src, dst;
  for (int64_t j = 0; j < k; j++) {
    for (int64_t i = 0; i < m; i++) {
      src.push_back(static_cast<uint64_t>(i * rr * elem_bytes * c + j * tc * elem_bytes));
    }
    dst.push_back(static_cast<uint64_t>(j * tc * elem_bytes * r));
  }
  auto so = cpython_set_order(src), dso = cpython_set_order(dst);
  std::vector<uint32_t> out;
  out.reserve((so.size() + dso.size()) * 5);
  for (int rep = 0; rep < 5; rep++) {
    out.insert(out.end(), so.begin(), so.end());
    out.insert(out.end(), dso.begin(), dso.end());
  }
  return out;
}

std::vector<uint8_t> axera_short_unit_decode(const std::vector<uint8_t>& stream) {
  std::vector<uint8_t> out;
  size_t i = 0, n = stream.size();
  while (i < n) {
    uint8_t t = stream[i];
    if (t < 0x80) {
      size_t j = i + 1 + static_cast<size_t>(t) + 1;
      if (j > n) throw Error("axera_short_unit_decode: literal run overruns stream");
      out.insert(out.end(), stream.begin() + static_cast<std::ptrdiff_t>(i + 1),
                 stream.begin() + static_cast<std::ptrdiff_t>(j));
      i = j;
      continue;
    }
    if (i + 1 >= n) throw Error("axera_short_unit_decode: truncated back-reference");
    size_t length = static_cast<size_t>(t & 0x1F) + 3;
    size_t off = (static_cast<size_t>(stream[i + 1]) << 2) | ((t >> 5) & 3);
    i += 2;
    if ((t & 0x1F) == 0x1F) {
      if (i >= n) throw Error("axera_short_unit_decode: missing length extension");
      length += stream[i++];
    }
    if (off == 0 || off > out.size()) throw Error("axera_short_unit_decode: invalid offset");
    size_t start = out.size() - off;
    for (size_t k = 0; k < length; k++) out.push_back(out[start + k]);
  }
  return out;
}

std::vector<uint8_t> axera_short_unit_encode(const std::vector<uint8_t>& raw) {
  constexpr size_t kMinMatch = 3;
  constexpr size_t kMaxShort = 0x1E + kMinMatch;       // 33
  constexpr size_t kMaxMatch = 0x1F + kMinMatch + 0xFF; // 289
  constexpr size_t kMaxOffset = 0x3FF;                  // 1023
  constexpr size_t kMaxLiteral = 0x80;                  // 128
  constexpr size_t kNativeMinOffset = 25;
  constexpr size_t kNativeMinMatch = 4;
  constexpr size_t kNativeTailLiterals = 12;

  std::vector<uint8_t> out, lit;
  auto flush_lit = [&]() {
    for (size_t k = 0; k < lit.size(); k += kMaxLiteral) {
      size_t chunk = std::min(kMaxLiteral, lit.size() - k);
      out.push_back(static_cast<uint8_t>(chunk - 1));
      out.insert(out.end(), lit.begin() + static_cast<std::ptrdiff_t>(k),
                 lit.begin() + static_cast<std::ptrdiff_t>(k + chunk));
    }
    lit.clear();
  };

  std::unordered_map<uint32_t, std::vector<size_t>> chains;
  auto key4 = [&](size_t pos) -> uint32_t {
    uint32_t k = 0;
    std::memcpy(&k, raw.data() + pos, 4);
    return k;
  };

  const size_t n = raw.size();
  size_t i = 0;
  while (i < n) {
    size_t best_len = 0, best_off = 0;
    if (i + kNativeMinMatch <= n) {
      auto it = chains.find(key4(i));
      if (it != chains.end()) {
        const auto& vec = it->second;
        for (size_t idx = vec.size(); idx-- > 0;) {
          size_t p = vec[idx];
          size_t off = i - p;
          if (off < kNativeMinOffset) continue;
          if (off > kMaxOffset) break;
          size_t limit = std::min({kMaxMatch, n - i, off});
          size_t len = kNativeMinMatch;
          while (len < limit && raw[p + len] == raw[i + len]) len++;
          if (len > best_len) {
            best_len = len;
            best_off = off;
          }
        }
      }
    }
    if (n > kNativeTailLiterals + i) best_len = std::min(best_len, n - kNativeTailLiterals - i);
    else best_len = 0;

    size_t step = (best_len >= kNativeMinMatch) ? best_len : 1;
    for (size_t p = i; p < i + step; p++) {
      if (p + kNativeMinMatch <= n) chains[key4(p)].push_back(p);
    }
    if (step > 1) {
      flush_lit();
      uint8_t hi = static_cast<uint8_t>((best_off & 3) << 5);
      if (best_len <= kMaxShort) {
        out.push_back(static_cast<uint8_t>(0x80 | hi | (best_len - kMinMatch)));
        out.push_back(static_cast<uint8_t>(best_off >> 2));
      } else {
        out.push_back(static_cast<uint8_t>(0x80 | hi | 0x1F));
        out.push_back(static_cast<uint8_t>(best_off >> 2));
        out.push_back(static_cast<uint8_t>(best_len - kMaxShort - 1));
      }
    } else {
      lit.push_back(raw[i]);
    }
    i += step;
  }
  flush_lit();
  return out;
}

namespace {

uint16_t read_u16_le(const std::vector<uint8_t>& b, size_t off) {
  return static_cast<uint16_t>(b[off]) | (static_cast<uint16_t>(b[off + 1]) << 8);
}

uint32_t read_u32_le(const std::vector<uint8_t>& b, size_t off) {
  return static_cast<uint32_t>(b[off]) | (static_cast<uint32_t>(b[off + 1]) << 8) |
         (static_cast<uint32_t>(b[off + 2]) << 16) | (static_cast<uint32_t>(b[off + 3]) << 24);
}

int32_t read_i32_le(const std::vector<uint8_t>& b, size_t off) {
  uint32_t u = read_u32_le(b, off);
  int32_t s = 0;
  std::memcpy(&s, &u, 4);
  return s;
}

bool parse_tables_at(const std::vector<uint8_t>& mc, size_t vec,
                     std::vector<std::map<int, uint32_t>>& out_tables) {
  if (vec + 4 > mc.size()) return false;
  uint32_t n = read_u32_le(mc, vec);
  if (n < 1 || n > 64 || vec + 4 + 4 * static_cast<size_t>(n) > mc.size()) return false;
  out_tables.clear();
  out_tables.reserve(n);
  for (uint32_t k = 0; k < n; k++) {
    size_t p = vec + 4 + 4 * static_cast<size_t>(k);
    uint32_t rel = read_u32_le(mc, p);
    if (p + rel + 4 > mc.size()) return false;
    size_t tpos = p + rel;
    int32_t voff = read_i32_le(mc, tpos);
    if (voff > static_cast<int32_t>(tpos)) return false;
    int64_t vt_s = static_cast<int64_t>(tpos) - static_cast<int64_t>(voff);
    if (vt_s < 0 || static_cast<size_t>(vt_s) + 4 > mc.size()) return false;
    size_t vt = static_cast<size_t>(vt_s);
    uint16_t vsz = read_u16_le(mc, vt);
    uint16_t tsz = read_u16_le(mc, vt + 2);
    if (vsz < 4 || vt + vsz > mc.size() || tpos + tsz > mc.size()) return false;
    std::map<int, uint32_t> fields;
    for (int f = 0; f < (vsz - 4) / 2; f++) {
      uint16_t foff = read_u16_le(mc, vt + 4 + 2 * static_cast<size_t>(f));
      if (foff == 0) continue;
      if (tpos + foff + 2 > mc.size()) return false;
      if (foff + 4 <= tsz && tpos + foff + 4 <= mc.size())
        fields[f] = read_u32_le(mc, tpos + foff);
      else
        fields[f] = read_u16_le(mc, tpos + foff);
    }
    out_tables.push_back(std::move(fields));
  }
  return true;
}

bool tiling_ok(const std::vector<uint8_t>& mc, size_t vec) {
  std::vector<std::map<int, uint32_t>> tables;
  if (!parse_tables_at(mc, vec, tables)) return false;
  uint64_t sum_words = 0;
  for (const auto& t : tables) {
    auto it = t.find(2);
    if (it != t.end()) sum_words += it->second;
  }
  size_t pad = vec % 8;
  if (pad != 0 && pad != 4) return false;
  if (vec < pad + 8 * sum_words) return false;
  return true;
}

size_t find_tail_vector(const std::vector<uint8_t>& mc) {
  if (mc.size() < 16) throw Error("axera_mcode_parse_manifest: blob too small");
  // Anchor on 0xa1 0x00 0x40 0x02 or fallback to 297.
  size_t first_verb = 297;
  for (size_t i = 0; i + 4 <= mc.size(); i++) {
    if (mc[i] == 0xA1 && mc[i + 1] == 0x00 && mc[i + 2] == 0x40 && mc[i + 3] == 0x02) {
      if (i > 0) first_verb = i;
      break;
    }
  }
  if (first_verb > mc.size()) first_verb = mc.size();

  auto check_candidate = [&](size_t t) -> bool {
    if (t + 4 > mc.size() - 4) return false;
    uint32_t n = read_u32_le(mc, t);
    if (n < 1 || n > 64 || t + 4 + 4 * static_cast<size_t>(n) > mc.size()) return false;
    uint32_t prev = 0;
    for (uint32_t k = 0; k < n; k++) {
      uint32_t off = read_u32_le(mc, t + 4 + 4 * static_cast<size_t>(k));
      if (off == 0 || off >= 8192 || off < prev) return false;
      prev = off;
    }
    return true;
  };

  for (size_t o = 0; o + 3 < first_verb; o += 4) {
    uint64_t t = static_cast<uint64_t>(o) + read_u32_le(mc, o);
    if (t > first_verb && t < mc.size() - 8 && check_candidate(static_cast<size_t>(t))) {
      return static_cast<size_t>(t);
    }
  }
  for (size_t o = 0; o + 64 < mc.size(); o += 4) {
    uint64_t t = static_cast<uint64_t>(o) + read_u32_le(mc, o);
    if (t > 0 && t < mc.size() - 8 && check_candidate(static_cast<size_t>(t)) &&
        tiling_ok(mc, static_cast<size_t>(t))) {
      return static_cast<size_t>(t);
    }
  }
  throw Error("axera_mcode_parse_manifest: no header word points at a tail table vector");
}

}  // namespace

AxeraMCodeManifest axera_mcode_parse_manifest(const std::vector<uint8_t>& mc) {
  size_t vec = find_tail_vector(mc);
  std::vector<std::map<int, uint32_t>> tables;
  if (!parse_tables_at(mc, vec, tables))
    throw Error("axera_mcode_parse_manifest: invalid FlatBuffers tail tables");
  size_t pad = vec % 8;
  if (pad != 0 && pad != 4)
    throw Error("axera_mcode_parse_manifest: tail vector is not 4-byte aligned");
  if (vec < pad) throw Error("axera_mcode_parse_manifest: invalid tail padding");
  for (size_t i = vec - pad; i < vec; i++) {
    if (mc[i] != 0) throw Error("axera_mcode_parse_manifest: non-zero tail padding");
  }
  uint64_t total_bytes = 0;
  for (const auto& t : tables) {
    auto it = t.find(2);
    total_bytes += 8ULL * (it == t.end() ? 0ULL : it->second);
  }
  if (vec - pad < total_bytes)
    throw Error("axera_mcode_parse_manifest: segment lengths exceed tail vector offset");

  AxeraMCodeManifest m;
  m.header_bytes = vec - pad - static_cast<size_t>(total_bytes);
  m.tail_vector = vec;
  m.tail_padding = pad;
  size_t pos = m.header_bytes;
  for (size_t k = tables.size(); k-- > 0;) {
    const auto& t = tables[k];
    size_t len = 8ULL * (t.count(2) ? t.at(2) : 0ULL);
    bool comp = t.count(5) != 0;
    size_t clen = comp ? t.at(5) : 0;
    m.segments.push_back(AxeraMCodeSegment{pos, len, comp, clen});
    pos += len;
  }
  return m;
}

std::vector<std::string> axera_mcode_check_manifest(const std::vector<uint8_t>& mc) {
  std::vector<std::string> bad;
  AxeraMCodeManifest m;
  try {
    m = axera_mcode_parse_manifest(mc);
  } catch (const Error& e) {
    bad.push_back(std::string("tail: ") + e.what());
    return bad;
  }
  if (m.segments.empty()) {
    bad.push_back("segments: empty manifest");
    return bad;
  }
  size_t end = m.segments.back().offset + m.segments.back().length;
  if (end != m.tail_vector - m.tail_padding) {
    bad.push_back("segments: do not tile to tail vector");
  }
  for (size_t i = 0; i < m.segments.size(); i++) {
    const auto& seg = m.segments[i];
    if (seg.length % 8 != 0) bad.push_back("segment " + std::to_string(i) + ": length not multiple of 8");
    if (seg.offset < m.header_bytes || seg.offset + seg.length > mc.size()) {
      bad.push_back("segment " + std::to_string(i) + ": leaves blob");
      continue;
    }
    if (seg.compressed) {
      if (seg.compressed_len > seg.length) {
        bad.push_back("segment " + std::to_string(i) + ": compressed_len exceeds segment length");
        continue;
      }
      if (seg.compressed_len < 4 || mc[seg.offset] >= 0x80 ||
          mc[seg.offset + 1] != 0xA7 || mc[seg.offset + 2] != 0x00 || mc[seg.offset + 3] != 0x00) {
        bad.push_back("segment " + std::to_string(i) + ": missing compressed a7 00 00 header");
      }
      try {
        std::vector<uint8_t> stream(mc.begin() + static_cast<std::ptrdiff_t>(seg.offset),
                                    mc.begin() + static_cast<std::ptrdiff_t>(seg.offset + seg.compressed_len));
        std::vector<uint8_t> raw = axera_short_unit_decode(stream);
        if (raw.size() % 8 != 0)
          bad.push_back("segment " + std::to_string(i) + ": decompressed size not multiple of 8");
      } catch (const Error& e) {
        bad.push_back("segment " + std::to_string(i) + ": short_unit_decode failed: " + e.what());
      }
    } else if (seg.length >= 3) {
      if (mc[seg.offset] != 0xA7 || mc[seg.offset + 1] != 0x00 || mc[seg.offset + 2] != 0x00) {
        bad.push_back("segment " + std::to_string(i) + ": missing uncompressed a7 00 00 header");
      }
    }
  }
  return bad;
}

AxeraMCodeProgram& AxeraMCodeProgram::verb(uint8_t verb, uint8_t field, uint8_t bank,
                                           const std::vector<uint8_t>& operand) {
  if (verb != 0xA1 && verb != 0xA2 && verb != 0xA3 && verb != 0xA7 && verb != 0xA8 && verb != 0xA9)
    throw Error("AxeraMCodeProgram::verb: unsupported verb");
  if (operand.size() != 3 && operand.size() != 4)
    throw Error("AxeraMCodeProgram::verb: operand must be 3 or 4 bytes");
  std::vector<uint8_t> rec{verb, 0x00, field, bank};
  rec.insert(rec.end(), operand.begin(), operand.end());
  bytes_.push_back(std::move(rec));
  return *this;
}

AxeraMCodeProgram& AxeraMCodeProgram::short_unit(int prefix_width, const std::vector<uint8_t>& payload,
                                                 uint8_t tag, uint8_t reg, const std::vector<uint8_t>& extra) {
  if (prefix_width < 0 || prefix_width > 4)
    throw Error("AxeraMCodeProgram::short_unit: width must be 0..4");
  if (payload.size() != static_cast<size_t>(prefix_width) + 1)
    throw Error("AxeraMCodeProgram::short_unit: payload length must equal width + 1");
  if (tag == 0x9F && extra.size() != 1)
    throw Error("AxeraMCodeProgram::short_unit: tag 0x9f requires 1 extra byte");
  if (tag != 0x9F && !extra.empty())
    throw Error("AxeraMCodeProgram::short_unit: only tag 0x9f supports extra byte");
  std::vector<uint8_t> rec;
  rec.push_back(static_cast<uint8_t>(prefix_width));
  rec.insert(rec.end(), payload.begin(), payload.end());
  rec.push_back(tag);
  rec.push_back(reg);
  rec.insert(rec.end(), extra.begin(), extra.end());
  bytes_.push_back(std::move(rec));
  return *this;
}

AxeraMCodeProgram& AxeraMCodeProgram::bare(uint8_t tag, uint8_t reg) {
  bytes_.push_back({tag, reg});
  return *this;
}

AxeraMCodeProgram& AxeraMCodeProgram::raw(uint8_t byte) {
  bytes_.push_back({byte});
  return *this;
}

std::vector<uint8_t> AxeraMCodeProgram::encode() const {
  std::vector<uint8_t> out;
  for (const auto& rec : bytes_) out.insert(out.end(), rec.begin(), rec.end());
  return out;
}

}  // namespace nfcuop
