// onnx2hir: an ONNX model as JSON of its nfcuop::hir graph, for a generator that matches its own units on the operators (scripts/onnx-nvdla.rb).
// The model is read by hir::Graph::from_onnx, so what it takes, its shapes and its dtypes are those of the rest of uop: Constant nodes are
// initializers here, and a uint8 tensor that quantization reads is the int8 one of values less by 128. An initializer's data is the hex of its
// little-endian bytes. Exit 3: hir does not take the model.
//
//   onnx2hir model.onnx > graph.json
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>

#include "nfcuop_hir.hpp"

using nfcuop::Array;
using nfcuop::DType;
namespace hir = nfcuop::hir;

static std::string quoted(const std::string& s) {
  std::string o = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') o += '\\', o += c;
    else if (static_cast<unsigned char>(c) < 32) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); o += b; }
    else o += c;
  }
  return o + "\"";
}

template <class It, class F>
static std::string list(It begin, It end, F f) {
  std::string o = "[";
  for (It it = begin; it != end; ++it) o += (it == begin ? "" : ",") + f(*it);
  return o + "]";
}

static std::string tensor(const Array& a) {
  static const char* digit = "0123456789abcdef";
  std::string hex;
  for (const auto& s : a.data) {
    unsigned char b[8];
    size_t n = 0;
    switch (a.dtype) {
      case DType::Bool: case DType::Int8: b[0] = static_cast<unsigned char>(s.i); n = 1; break;
      case DType::Int32: { int32_t x = static_cast<int32_t>(s.i); std::memcpy(b, &x, n = 4); break; }
      case DType::Int64: { int64_t x = s.i; std::memcpy(b, &x, n = 8); break; }
      case DType::Float32: { float x = static_cast<float>(s.f); std::memcpy(b, &x, n = 4); break; }
      case DType::Float64: { double x = s.f; std::memcpy(b, &x, n = 8); break; }
    }
    for (size_t k = 0; k < n; k++) hex += digit[b[k] >> 4], hex += digit[b[k] & 15];
  }
  return "\"dtype\":" + std::to_string(hir::onnx_dtype(a.dtype)) + ",\"dims\":" + list(a.shape.begin(), a.shape.end(), [](int64_t d) { return std::to_string(d); }) +
         ",\"data\":\"" + hex + "\"";
}

static std::string number(double v) {
  char b[40];
  std::snprintf(b, sizeof b, "%.17g", v);
  return b;  // (Ruby's JSON reads Infinity and NaN with allow_nan)
}

static std::string attribute(const hir::Attribute& a) {
  auto ints = [](int64_t v) { return std::to_string(v); };
  switch (a.kind) {
    case hir::AttrKind::Int: return std::to_string(a.i);
    case hir::AttrKind::Ints: return list(a.ints.begin(), a.ints.end(), ints);
    case hir::AttrKind::String: return quoted(a.s);
    case hir::AttrKind::Float: return number(a.f);
    case hir::AttrKind::Floats: return list(a.floats.begin(), a.floats.end(), number);
    case hir::AttrKind::Tensor: return "{" + tensor(a.t) + "}";
  }
  return "null";
}

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "usage: onnx2hir model.onnx > graph.json\n";
    return 2;
  }
  std::ifstream f(argv[1], std::ios::binary);
  if (!f) { std::cerr << "onnx2hir: cannot read " << argv[1] << "\n"; return 2; }
  std::stringstream buf;
  buf << f.rdbuf();
  try {
    std::vector<int> outs;
    hir::Graph g = hir::Graph::from_onnx(buf.str(), &outs);
    auto name = [&](int id) { return quoted(id < 0 ? "" : g.value(id).name); };
    auto value = [&](int id) {
      std::string dims = list(g.value(id).shape.begin(), g.value(id).shape.end(), [](int64_t d) { return std::to_string(d); });
      if (g.symbolic(id)) {
        const hir::Dims d = g.dims(id);
        dims = list(d.begin(), d.end(), [](const hir::Dim& x) { const std::string s = x.str(); return s.find_first_not_of("0123456789") == std::string::npos ? s : quoted(s); });
      }
      return "{\"name\":" + name(id) + ",\"dtype\":" + std::to_string(hir::onnx_dtype(g.value(id).dtype)) + ",\"dims\":" + dims + "}";
    };
    std::string inits;
    for (size_t id = 0; id < g.num_values(); id++)
      if (const Array* a = g.initializer(static_cast<int>(id))) inits += (inits.empty() ? "" : ",") + ("{\"name\":" + name(static_cast<int>(id)) + "," + tensor(*a) + "}");
    const auto& nodes = g.nodes();
    std::cout << "{\"inputs\":" << list(g.inputs().begin(), g.inputs().end(), value) << ",\"outputs\":" << list(outs.begin(), outs.end(), value)
              << ",\"initializers\":[" << inits << "],\"nodes\":" << list(nodes.begin(), nodes.end(), [&](const hir::Node& n) {
                   std::string attrs;
                   for (const auto& a : n.attrs) attrs += (attrs.empty() ? "" : ",") + quoted(a.name) + ":" + attribute(a);
                   return "{\"op\":" + quoted(n.op) + ",\"domain\":" + quoted(n.domain) + ",\"name\":" + quoted(n.name) + ",\"inputs\":" + list(n.inputs.begin(), n.inputs.end(), name) +
                          ",\"outputs\":" + list(n.outputs.begin(), n.outputs.end(), name) + ",\"attrs\":{" + attrs + "}}";
                 })
              << "}\n";
  } catch (const std::exception& e) {
    std::cerr << e.what() << "\n";
    return 3;
  }
  return 0;
}
