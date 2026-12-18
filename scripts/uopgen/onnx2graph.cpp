// onnx2graph: an ONNX model as the UOp graph JSON that uopgen reads (nfcuop::graph_json), for the fusion policy's corpus
// (docs/notes/uop-mlgo.md). The model is read by hir::Graph::from_onnx and lowered with hir::Lowerer: its operators become the UOps the
// renderer sees, shared subexpressions and all. Weights that are not one repeated value become inputs named _buf0, _buf1, ...;
// the graph inputs keep their names. The model must have static shapes.
//
//   onnx2graph [--weights] model.onnx > model.json
//
// --weights adds "buffers": {name: {"dtype", "shape", "data"}} for those inputs (the values of the model's initializers, float32 and
// integers as decimal text), so the graph can be run: scripts/uopgen/decide/onnx_policy.rb compiles a policy model this way.
#include <cstdio>
#include <fstream>
#include <iostream>
#include <sstream>

#include "nfcuop_cgen.hpp"
#include "nfcuop_hir.hpp"
#include "nfcuop_ut.hpp"

int main(int argc, char** argv) {
  bool weights = argc == 3 && std::string(argv[1]) == "--weights";
  if (argc != 2 && !weights) {
    std::cerr << "usage: onnx2graph [--weights] model.onnx > model.json\n";
    return 2;
  }
  const char* path = argv[weights ? 2 : 1];
  try {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error(std::string("cannot read ") + path);
    std::stringstream buf;
    buf << f.rdbuf();
    std::vector<int> outs;
    nfcuop::hir::Graph g = nfcuop::hir::Graph::from_onnx(buf.str(), &outs);
    nfcuop::ut::Session s;
    nfcuop::hir::Lowerer low(g, s);
    std::vector<const nfcuop::UOp*> roots;
    for (int o : outs) roots.push_back(low.get(o).uop());
    std::string json = nfcuop::graph_json(roots);
    if (weights) {
      while (!json.empty() && (json.back() == '\n' || json.back() == '}')) json.pop_back();   // the closing "}\n"
      std::ostringstream o;
      o << ", \"buffers\": {";
      bool first = true;
      for (const auto& kv : s.buffers()) {
        const nfcuop::Array& a = kv.second;
        o << (first ? "" : ", ") << "\"" << kv.first << "\": {\"dtype\": \"" << nfcuop::name(a.dtype) << "\", \"shape\": [";
        first = false;
        for (size_t k = 0; k < a.shape.size(); k++) o << (k ? ", " : "") << a.shape[k];
        o << "], \"data\": [";
        for (size_t k = 0; k < a.data.size(); k++) {
          char b[40];
          if (nfcuop::is_float(a.dtype)) std::snprintf(b, sizeof b, "%.9g", a.data[k].f);
          else std::snprintf(b, sizeof b, "%lld", static_cast<long long>(a.data[k].i));
          o << (k ? ", " : "") << b;
        }
        o << "]}";
      }
      json += o.str() + "}}\n";
    }
    std::cout << json;
  } catch (const std::exception& e) {
    std::cerr << "onnx2graph: " << e.what() << "\n";
    return 1;
  }
  return 0;
}
