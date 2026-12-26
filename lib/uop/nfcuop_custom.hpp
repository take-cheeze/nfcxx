// Graphs with custom operators (hir::register_custom_op), run in steps: each custom node is a step, and the ONNX operators between
// two of them are one step, lowered and fused together as a graph without custom operators is.
//
//   hir::register_custom_op("my", "Sort", {infer, eval, {}});
//   auto k = g.add_custom_node("my", "Sort", {x});
//   std::vector<Array> out = nfcuop::evaluate_steps(g, {g.add_node("Relu", {k[0]})}, feeds);
//
// nfcuop_cuda_graph.hpp runs the same steps on a GPU. See docs/notes/uop-custom-ops.md.
#pragma once
#include <map>
#include <string>
#include <vector>

#include "nfcuop_hir.hpp"

namespace nfcuop {

struct GraphStep {
  int node = -1;             // the custom node, or -1: ONNX operators
  std::vector<int> reads;    // the values it needs: inputs of the graph, outputs of earlier steps, a custom node's initializers
  std::vector<int> writes;   // the values it stores: a custom node's outputs, or what a later step or the caller reads
};

// The steps that compute `outputs`, in order. An output is distinct from the others and is computed: neither an input nor an
// initializer (pass it through Identity). The graph has no symbols (Graph::bind). A custom node runs as soon as the custom nodes before
// it have run: nodes that share more than their inputs and outputs need a value that says so, which each of them takes and gives. An
// ONNX operator is in the step before its first reader, unless a custom node takes the place of one of its inputs earlier.
std::vector<GraphStep> plan_steps(const hir::Graph& g, const std::vector<int>& outputs);

// The UOp roots of an ONNX step, one per value in `writes`; what the step reads are inputs of their names.
std::vector<const UOp*> lower_step(const hir::Graph& g, const GraphStep& step, ut::Session& s);

// The interpreter: UOps for the ONNX steps, CustomOp::eval for the custom nodes. Checks what eval returns against infer. `values`
// gets every value that a step stored, by its name.
std::vector<Array> evaluate_steps(const hir::Graph& g, const std::vector<int>& outputs, const std::map<std::string, Array>& feeds,
                                  std::map<std::string, Array>* values = nullptr);

}  // namespace nfcuop
