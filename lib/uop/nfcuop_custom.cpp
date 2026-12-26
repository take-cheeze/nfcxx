// The steps of a graph with custom operators, and their evaluation. See nfcuop_custom.hpp.
#include "nfcuop_custom.hpp"

#include <algorithm>
#include <set>

namespace nfcuop {

using hir::Node;

std::vector<GraphStep> plan_steps(const hir::Graph& g, const std::vector<int>& outputs) {
  const std::vector<Node>& nodes = g.nodes();
  const std::set<int> wanted(outputs.begin(), outputs.end());
  if (outputs.empty() || wanted.size() != outputs.size()) throw Error("plan_steps: the outputs must be distinct, and at least one");
  std::vector<char> need(nodes.size(), 0);
  auto mark = [&](int v) { if (v >= 0 && g.producer(v) >= 0) need[static_cast<size_t>(g.producer(v))] = 1; };
  for (int o : outputs) {
    if (g.producer(o) < 0) throw Error("plan_steps: output " + g.value(o).name + " is an input or an initializer; pass it through Identity");
    mark(o);
  }
  for (size_t k = nodes.size(); k-- > 0;)   // the nodes are in topological order
    if (need[k]) for (int in : nodes[k].inputs) mark(in);

  // level: how many custom nodes in a row a value needs. fixed: it depends on initializers only, so a step computes it for itself
  std::vector<int> level(g.num_values(), 0);
  std::vector<char> fixed(g.num_values(), 0);
  std::vector<int> at(nodes.size(), 0);   // the level a node runs at: at first, as early as it can
  int levels = 0;
  for (size_t v = 0; v < g.num_values(); v++) fixed[v] = g.initializer(static_cast<int>(v)) != nullptr;
  for (size_t k = 0; k < nodes.size(); k++) {
    if (!need[k]) continue;
    const bool custom = !nodes[k].domain.empty();
    bool all_fixed = !custom;
    for (int in : nodes[k].inputs) {
      if (in < 0) continue;
      at[k] = std::max(at[k], level[static_cast<size_t>(in)]);
      all_fixed = all_fixed && fixed[static_cast<size_t>(in)];
    }
    for (int o : nodes[k].outputs) {
      level[static_cast<size_t>(o)] = at[k] + custom;
      fixed[static_cast<size_t>(o)] = all_fixed;
    }
    levels = std::max(levels, at[k] + 1);
  }
  // An ONNX operator moves to the first level that reads it: what a late step makes of the graph's inputs is fused into that step, not
  // stored meanwhile. Not when a custom node takes the place of one of its inputs before that: the input would have to be copied.
  std::vector<int> replaced(g.num_values(), levels);   // the level at which a value's buffer is taken
  for (size_t k = 0; k < nodes.size(); k++) {
    if (!need[k] || nodes[k].domain.empty()) continue;
    const hir::CustomOp* c = hir::find_custom_op(nodes[k].domain, nodes[k].op);
    if (!c || !c->in_place) continue;
    for (const auto& p : c->in_place(nodes[k])) {
      int& r = replaced[static_cast<size_t>(nodes[k].inputs[static_cast<size_t>(p.second)])];
      r = std::min(r, at[k]);
    }
  }
  std::vector<int> reader(g.num_values(), levels);   // the first level that reads a value
  for (size_t k = nodes.size(); k-- > 0;) {
    if (!need[k]) continue;
    if (nodes[k].domain.empty() && !wanted.count(nodes[k].output)) {
      const int late = reader[static_cast<size_t>(nodes[k].output)];
      bool free = true;
      for (int in : nodes[k].inputs) if (in >= 0 && replaced[static_cast<size_t>(in)] < late) free = false;
      if (free) at[k] = late;
      level[static_cast<size_t>(nodes[k].output)] = at[k];
    }
    for (int in : nodes[k].inputs) if (in >= 0) reader[static_cast<size_t>(in)] = std::min(reader[static_cast<size_t>(in)], at[k]);
  }
  // what the ONNX step of each level stores: what the caller, a custom node or a later level reads
  std::set<int> stored(wanted);
  for (size_t k = 0; k < nodes.size(); k++) {
    if (!need[k]) continue;
    for (int in : nodes[k].inputs)
      if (in >= 0 && g.producer(in) >= 0 && (!nodes[k].domain.empty() || (at[static_cast<size_t>(g.producer(in))] < at[k] && !fixed[static_cast<size_t>(in)]))) stored.insert(in);
  }
  auto is_custom = [&](int v) { return g.producer(v) >= 0 && !nodes[static_cast<size_t>(g.producer(v))].domain.empty(); };
  std::vector<GraphStep> steps;
  for (int l = 0; l < levels; l++) {
    GraphStep onnx;
    for (int v : stored)
      if (!is_custom(v) && level[static_cast<size_t>(v)] == l) onnx.writes.push_back(v);
    std::set<int> seen, reads;
    std::vector<int> stack(onnx.writes);
    while (!stack.empty()) {
      const int v = stack.back();
      stack.pop_back();
      if (!seen.insert(v).second || g.initializer(v)) continue;
      if (g.producer(v) < 0 || is_custom(v) || (stored.count(v) && level[static_cast<size_t>(v)] < l && !fixed[static_cast<size_t>(v)])) { reads.insert(v); continue; }
      for (int in : nodes[static_cast<size_t>(g.producer(v))].inputs) if (in >= 0) stack.push_back(in);
    }
    onnx.reads.assign(reads.begin(), reads.end());
    if (!onnx.writes.empty()) steps.push_back(std::move(onnx));
    for (size_t k = 0; k < nodes.size(); k++)
      if (need[k] && !nodes[k].domain.empty() && at[k] == l) steps.push_back({static_cast<int>(k), nodes[k].inputs, nodes[k].outputs});
  }
  return steps;
}

std::vector<const UOp*> lower_step(const hir::Graph& g, const GraphStep& step, ut::Session& s) {
  hir::Lowerer low(g, s, std::set<int>(step.reads.begin(), step.reads.end()));
  std::vector<const UOp*> roots;
  for (int v : step.writes) roots.push_back(low.get(v).uop());
  return roots;
}

std::vector<Array> evaluate_steps(const hir::Graph& g, const std::vector<int>& outputs, const std::map<std::string, Array>& feeds, std::map<std::string, Array>* values) {
  std::map<int, Array> have;
  auto get = [&](int v) -> const Array& {
    auto it = have.find(v);
    if (it != have.end()) return it->second;
    if (const Array* a = g.initializer(v)) return *a;
    const hir::Value& x = g.value(v);
    auto f = feeds.find(x.name);
    if (f == feeds.end()) throw Error("evaluate_steps: no value for input " + x.name);
    if (f->second.dtype != x.dtype || f->second.shape != x.shape || f->second.data.size() != static_cast<size_t>(numel(x.shape)))
      throw Error("evaluate_steps: input " + x.name + " is " + name(x.dtype) + to_string(x.shape) + ", given " + name(f->second.dtype) + to_string(f->second.shape));
    return f->second;
  };
  for (const GraphStep& st : plan_steps(g, outputs)) {
    std::vector<Array> out;
    if (st.node < 0) {
      ut::Session s;
      hir::Lowerer low(g, s, std::set<int>(st.reads.begin(), st.reads.end()));
      std::vector<ut::Tensor> ts;
      std::map<std::string, Array> in;
      for (int v : st.writes) ts.push_back(low.get(v));
      for (int v : st.reads) in[g.value(v).name] = get(v);
      out = s.eval_all(ts, in);
    } else {
      const Node& n = g.nodes()[static_cast<size_t>(st.node)];
      const std::string what = n.domain + "::" + n.op;
      const hir::CustomOp* c = hir::find_custom_op(n.domain, n.op);
      if (!c || !c->eval) throw Error("evaluate_steps: " + what + " has no reference evaluation");
      std::vector<Array> in;
      for (int v : st.reads) in.push_back(get(v));
      out = c->eval(n, in);
      if (out.size() != st.writes.size()) throw Error(what + ": evaluated " + std::to_string(out.size()) + " outputs of " + std::to_string(st.writes.size()));
      for (size_t k = 0; k < out.size(); k++) {
        const hir::Value& v = g.value(st.writes[k]);
        if (out[k].dtype != v.dtype || out[k].shape != v.shape || out[k].data.size() != static_cast<size_t>(numel(v.shape)))
          throw Error(what + ": output " + std::to_string(k) + " is " + name(out[k].dtype) + to_string(out[k].shape) + ", inferred " + name(v.dtype) + to_string(v.shape));
      }
    }
    for (size_t k = 0; k < out.size(); k++) have[st.writes[k]] = std::move(out[k]);
  }
  std::vector<Array> res;
  for (int o : outputs) res.push_back(have.at(o));
  if (values) for (auto& kv : have) (*values)[g.value(kv.first).name] = std::move(kv.second);
  return res;
}

}  // namespace nfcuop
