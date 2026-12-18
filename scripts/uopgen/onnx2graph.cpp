// onnx2graph: an ONNX model as the UOp graph JSON that uopgen reads (nfcuop::graph_json), for the fusion policy's corpus
// (docs/notes/uop-mlgo.md). The model is read by hir::Graph::from_onnx and lowered with hir::Lowerer: its operators become the UOps the
// renderer sees, shared subexpressions and all. Weights that are not one repeated value become inputs named _buf0, _buf1, ...;
// the graph inputs keep their names. The model must have static shapes.
//
//   onnx2graph model.onnx > model.json
#include <fstream>
#include <iostream>
#include <sstream>

#include "nfcuop_cgen.hpp"
#include "nfcuop_hir.hpp"
#include "nfcuop_ut.hpp"

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "usage: onnx2graph model.onnx > model.json\n";
    return 2;
  }
  try {
    std::ifstream f(argv[1], std::ios::binary);
    if (!f) throw std::runtime_error(std::string("cannot read ") + argv[1]);
    std::stringstream buf;
    buf << f.rdbuf();
    std::vector<int> outs;
    nfcuop::hir::Graph g = nfcuop::hir::Graph::from_onnx(buf.str(), &outs);
    nfcuop::ut::Session s;
    nfcuop::hir::Lowerer low(g, s);
    std::vector<const nfcuop::UOp*> roots;
    for (int o : outs) roots.push_back(low.get(o).uop());
    std::cout << nfcuop::graph_json(roots);
  } catch (const std::exception& e) {
    std::cerr << "onnx2graph: " << e.what() << "\n";
    return 1;
  }
  return 0;
}
