// CudaGraph: see nfcuop_cuda_graph.hpp.
#include "nfcuop_cuda_graph.hpp"

#include <algorithm>
#include <chrono>
#include <future>

#include "nfcuop_arena.hpp"
#include "nfcuop_raw.hpp"

namespace nfcuop {

namespace {

std::map<std::pair<std::string, std::string>, CudaCustomImpl>& cuda_ops() {
  static std::map<std::pair<std::string, std::string>, CudaCustomImpl> m;
  return m;
}

// What an ONNX step computes, without the names and ids of its values: two steps with one key have one program. The values are numbered
// in the order of their ids, the reads and the writes in theirs.
std::string step_key(const hir::Graph& g, const GraphStep& st, const std::function<bool(int)>& half) {
  std::string key;
  auto word = [&](const std::string& s) { key += std::to_string(s.size()) + ":" + s + ","; };
  auto number = [&](int64_t v) { key += std::to_string(v) + ","; };
  auto real = [&](double v) { key.append(reinterpret_cast<const char*>(&v), sizeof v); };
  auto shape = [&](DType d, const Shape& s) { word(std::string(name(d)) + to_string(s)); };
  auto array = [&](const Array& a) {
    shape(a.dtype, a.shape);
    for (const Scalar& x : a.data) is_float(a.dtype) ? real(x.f) : number(x.i);
  };
  const std::set<int> reads(st.reads.begin(), st.reads.end());
  std::set<int> used;
  std::vector<int> stack(st.writes);
  while (!stack.empty()) {
    const int v = stack.back();
    stack.pop_back();
    if (!used.insert(v).second || reads.count(v) || g.initializer(v)) continue;
    for (int in : g.nodes()[static_cast<size_t>(g.producer(v))].inputs) if (in >= 0) stack.push_back(in);
  }
  std::map<int, int64_t> at;
  for (int v : used) at.emplace(v, static_cast<int64_t>(at.size()));
  for (int v : used) {
    if (reads.count(v)) {
      key += half(v) ? "h" : "r";
      number(std::find(st.reads.begin(), st.reads.end(), v) - st.reads.begin());
      shape(g.value(v).dtype, g.value(v).shape);
    } else if (const Array* a = g.initializer(v)) {
      key += "c";
      array(*a);
    } else {
      const hir::Node& n = g.nodes()[static_cast<size_t>(g.producer(v))];
      key += "n";
      word(n.op);
      for (int in : n.inputs) number(in < 0 ? -1 : at.at(in));
      for (const hir::Attribute& a : n.attrs) {
        key += "a" + std::to_string(static_cast<int>(a.kind));
        word(a.name);
        number(a.i);
        word(a.s);
        real(a.f);
        number(static_cast<int64_t>(a.ints.size()));
        for (int64_t x : a.ints) number(x);
        number(static_cast<int64_t>(a.floats.size()));
        for (double x : a.floats) real(x);
        if (a.kind == hir::AttrKind::Tensor) array(a.t);
      }
    }
    key += ";";
  }
  for (int v : st.writes) { key += half(v) ? "h" : "w"; number(at.at(v)); }
  return key;
}

const char* const kNoKernels = "#include <cuda_runtime.h>\nextern \"C\" int nfcuop_cuda_kernel(int, void* const*, void*) { return 0; }\n";

}  // namespace

void register_cuda_op(const std::string& domain, const std::string& op, CudaCustomImpl impl) { cuda_ops()[{domain, op}] = std::move(impl); }

std::shared_ptr<CudaGraph> CudaGraph::compile(const hir::Graph& g, const std::vector<int>& outputs, const CudaGraphOptions& opt, const CudaToolchain& tc_in) {
  CudaToolchain tc = tc_in;
  std::string why;
  if (tc.arch.empty() && !cuda_available(&why, &tc.arch)) throw Error("CudaGraph: " + why);
  const std::vector<GraphStep> plan = plan_steps(g, outputs);
  std::shared_ptr<CudaGraph> m(new CudaGraph());

  auto info = [&](int v) {
    const hir::Value& x = g.value(v);
    const bool half = opt.half.count(x.name) != 0;
    if (half && x.dtype != DType::Float32) throw Error("CudaGraph: " + x.name + " is " + name(x.dtype) + ", not Float32: its buffer cannot be fp16");
    return Info{x.name, x.dtype, x.shape, half, numel(x.shape) * (half ? 2 : dtype_size(x.dtype))};
  };
  std::map<int, int> out_at, last_read;
  std::set<std::string> known;
  for (size_t k = 0; k < outputs.size(); k++) { out_at[outputs[k]] = static_cast<int>(k); m->outs_.push_back(info(outputs[k])); }
  std::map<int, int64_t> in_at;
  for (size_t t = 0; t < plan.size(); t++)
    for (int v : plan[t].reads) last_read[v] = static_cast<int>(t);
  for (int v : g.inputs())
    if (last_read.count(v)) {
      in_at[v] = static_cast<int64_t>(m->ins_.size());
      m->ins_.push_back(info(v));
      m->in_names_.push_back(g.value(v).name);
    }
  for (const hir::Node& n : g.nodes()) for (int v : n.outputs) known.insert(g.value(v).name);
  for (int v : g.inputs()) known.insert(g.value(v).name);
  for (const std::string& h : opt.half) if (!known.count(h)) throw Error("CudaGraph: the graph has no value " + h + " (CudaGraphOptions::half)");

  // The intermediates: one buffer for a chain of in-place outputs, live from the first write to the last read. A chain that ends in an
  // output of the graph is in the caller's buffer from its start (`out`), so a state that goes through several nodes is copied at most once
  struct Life { int64_t bytes; int start, end, out; };
  std::vector<Life> lives;
  std::map<int, int> life_of;
  struct Alias { int o, i; size_t arg; };
  std::vector<std::vector<Alias>> aliases(plan.size());
  for (size_t t = 0; t < plan.size(); t++) {
    const GraphStep& st = plan[t];
    if (st.node >= 0) {
      const hir::Node& n = g.nodes()[static_cast<size_t>(st.node)];
      const hir::CustomOp* op = hir::find_custom_op(n.domain, n.op);
      if (!op) throw Error("CudaGraph: " + n.domain + "::" + n.op + " is not registered");
      for (const auto& p : op->in_place ? op->in_place(n) : std::vector<std::pair<int, int>>()) {
        const int o = st.writes[static_cast<size_t>(p.first)], i = st.reads[static_cast<size_t>(p.second)];
        if (info(o).half != info(i).half) throw Error("CudaGraph: " + g.value(o).name + " takes the place of " + g.value(i).name + ", but only one of them is fp16");
        aliases[t].push_back({o, i, static_cast<size_t>(p.second)});
        auto l = life_of.find(i);
        // a repeated input is read as well as overwritten: it keeps its buffer
        if (l == life_of.end() || last_read[i] != static_cast<int>(t) || std::count(st.reads.begin(), st.reads.end(), i) != 1) continue;
        if (out_at.count(o)) lives[static_cast<size_t>(l->second)].out = out_at[o];
        else life_of[o] = l->second;
      }
    }
    for (int v : st.writes) {
      const int end = std::max(static_cast<int>(t), last_read.count(v) ? last_read[v] : 0);
      if (out_at.count(v)) continue;
      if (life_of.count(v)) { Life& l = lives[static_cast<size_t>(life_of[v])]; l.end = std::max(l.end, end); continue; }
      life_of[v] = static_cast<int>(lives.size());
      lives.push_back({info(v).bytes, static_cast<int>(t), end, -1});
    }
  }
  std::vector<ArenaTensor> ts;
  for (size_t k = 0; k < lives.size(); k++)
    if (lives[k].out < 0) ts.push_back({"b" + std::to_string(k), lives[k].bytes, lives[k].start, lives[k].end});
  const ArenaPlan arena = plan_arena(ts, 256);
  m->arena_bytes_ = arena.arena_bytes;

  std::vector<Array> constants;
  std::map<int, int64_t> constant_at;
  auto constant = [&](const Array& a) { constants.push_back(a); return Buf{'c', static_cast<int64_t>(constants.size()) - 1}; };
  auto buf = [&](int v) -> Buf {
    if (out_at.count(v)) return {'o', out_at[v]};
    if (in_at.count(v)) return {'i', in_at[v]};
    if (const Array* a = g.initializer(v)) {
      if (!constant_at.count(v)) constant_at[v] = constant(*a).at;
      return {'c', constant_at[v]};
    }
    const int l = life_of.at(v);
    if (lives[static_cast<size_t>(l)].out >= 0) return {'o', lives[static_cast<size_t>(l)].out};
    return {'a', arena.offsets.at("b" + std::to_string(l))};
  };

  std::map<std::string, std::shared_future<std::shared_ptr<CudaModule>>> built;
  auto build = [&](const CudaProgram& p) {
    auto it = built.find(p.source);
    if (it == built.end() && opt.cache) {
      auto c = opt.cache->modules.find(p.source);
      if (c != opt.cache->modules.end()) {
        std::promise<std::shared_ptr<CudaModule>> ready;
        ready.set_value(c->second);
        it = built.emplace(p.source, ready.get_future().share()).first;
      }
    }
    if (it == built.end()) it = built.emplace(p.source, std::async(std::launch::async, [p, tc] { return CudaModule::compile(p, tc); }).share()).first;
    return it->second;
  };
  std::vector<std::shared_future<std::shared_ptr<CudaModule>>> modules(plan.size());
  std::vector<int64_t> scratch(plan.size(), 0);
  for (size_t t = 0; t < plan.size(); t++) {
    const GraphStep& st = plan[t];
    Step s;
    if (st.node < 0) {
      auto render = [&] {
        CudaGraphCache::Onnx r;
        ut::Session session;
        std::vector<const UOp*> roots = lower_step(g, st, session);
        for (const UOp*& u : roots) u = graph_rewrite(session.graph(), symbolic(), u);
        CudaOptions o;
        std::set<std::string> vars;
        for (const UOp* root : roots) for (const UOp* u : toposort(root)) if (u->op == Op::Var) vars.insert(u->name);
        for (int v : st.reads) if (info(v).half && vars.count(g.value(v).name)) o.half_inputs.insert(g.value(v).name);
        for (size_t k = 0; k < st.writes.size(); k++) if (info(st.writes[k]).half) o.half_outputs.insert(static_cast<int>(k));
        r.program = render_cuda(roots, o);
        for (const CInput& in : r.program.inputs) {
          auto b = session.buffers().find(in.name);
          if (b != session.buffers().end()) {
            r.inputs.push_back(-1 - static_cast<int>(r.constants.size()));
            r.constants.push_back(b->second);
          } else {
            r.inputs.push_back(static_cast<int>(std::find(st.reads.begin(), st.reads.end(), g.find_value(in.name)) - st.reads.begin()));
          }
        }
        return r;
      };
      CudaGraphCache::Onnx own;
      const CudaGraphCache::Onnx* r = &own;
      if (opt.cache) {
        const std::string key = step_key(g, st, [&](int v) { return info(v).half; });
        auto c = opt.cache->steps.find(key);
        if (c == opt.cache->steps.end()) c = opt.cache->steps.emplace(key, render()).first;
        r = &c->second;
      } else {
        own = render();
      }
      for (int i : r->inputs) s.in.push_back(i < 0 ? constant(r->constants[static_cast<size_t>(-1 - i)]) : buf(st.reads[static_cast<size_t>(i)]));
      for (int v : st.writes) s.out.push_back(buf(v));
      for (const CudaKernel& k : r->program.kernels) s.label += (s.label.empty() ? "" : "; ") + k.label;
      modules[t] = build(r->program);
    } else {
      const hir::Node& n = g.nodes()[static_cast<size_t>(st.node)];
      s.label = n.domain + "::" + n.op;
      auto impl = cuda_ops().find({n.domain, n.op});
      if (impl == cuda_ops().end()) throw Error("CudaGraph: " + s.label + " has no CUDA kernel (register_cuda_op)");
      CudaNode node{g, n, {}, {}};
      for (int v : st.reads) node.half_in.push_back(info(v).half);
      for (int v : st.writes) node.half_out.push_back(info(v).half);
      const CudaCustom c = impl->second(node);
      if (c.launch ? !c.entry.empty() : c.entry.empty()) throw Error("CudaGraph: " + s.label + " needs either an entry or a launch");
      for (int v : st.reads) s.in.push_back(buf(v));
      for (int v : st.writes) s.out.push_back(buf(v));
      for (const auto& a : aliases[t]) {
        const Buf from = buf(a.i), to = buf(a.o);
        const bool twice = std::count(st.reads.begin(), st.reads.end(), a.i) > 1;
        if (from.kind != to.kind || from.at != to.at) s.copies.push_back({a.arg, from, to, info(a.o).bytes, twice || last_read[a.i] > static_cast<int>(t) || out_at.count(a.i) != 0});
      }
      if (c.launch) {
        s.launch = c.launch;
        scratch[t] = c.scratch_bytes;
      } else {
        CudaProgram p;
        p.source = "#include <cuda_runtime.h>\n" + c.source + "\nextern \"C\" int nfcuop_cuda_kernel(int, void* const* buffers, void* stream) { return (int)" + c.entry +
                   "(buffers, (cudaStream_t)stream); }\n";
        for (int v : st.reads) p.inputs.push_back({"", g.value(v).dtype, g.value(v).shape, {}, {}, 0});
        for (int v : st.writes) p.outputs.push_back({g.value(v).dtype, g.value(v).shape, {}, {}, 0});
        p.arena_bytes = c.scratch_bytes;
        p.kernels.push_back({"custom", s.label, {}, 1, 1});
        modules[t] = build(p);
      }
    }
    m->steps_.push_back(std::move(s));
  }
  for (size_t t = 0; t < plan.size(); t++)
    if (modules[t].valid()) m->mem_ = m->steps_[t].module = modules[t].get();
  if (opt.cache) for (const auto& b : built) opt.cache->modules[b.first] = b.second.get();
  if (!m->mem_) {   // every step is the caller's own launch
    CudaProgram p;
    p.source = kNoKernels;
    m->mem_ = build(p).get();
    if (opt.cache) opt.cache->modules[p.source] = m->mem_;
  }
  for (size_t t = 0; t < plan.size(); t++) if (scratch[t]) m->steps_[t].scratch = m->mem_->alloc(static_cast<size_t>(scratch[t]));
  for (const Array& a : constants) {
    const std::vector<unsigned char> raw = raw_of(a);
    m->constants_.push_back(m->mem_->alloc(raw.size()));
    m->mem_->write(m->constants_.back(), raw.data(), raw.size());
  }
  if (m->arena_bytes_) m->arena_ = m->mem_->alloc(static_cast<size_t>(m->arena_bytes_));
  return m;
}

CudaGraph::~CudaGraph() {
  if (!mem_) return;
  std::vector<void*> all(constants_);
  all.insert(all.end(), own_in_.begin(), own_in_.end());
  all.insert(all.end(), own_out_.begin(), own_out_.end());
  for (const Step& s : steps_) all.push_back(s.scratch);
  all.push_back(arena_);
  for (void* p : all)
    if (p) try { mem_->free(p); } catch (const Error&) {}
}

void* CudaGraph::at(const Buf& b, const std::vector<void*>& in, const std::vector<void*>& out) const {
  const size_t k = static_cast<size_t>(b.at);
  return b.kind == 'i' ? in[k] : b.kind == 'o' ? out[k] : b.kind == 'c' ? constants_[k] : static_cast<char*>(arena_) + b.at;
}

void CudaGraph::run_step(const Step& s, const std::vector<void*>& in, const std::vector<void*>& out, void* stream) {
  std::vector<void*> i, o;
  for (const Buf& b : s.in) i.push_back(at(b, in, out));
  for (const Buf& b : s.out) o.push_back(at(b, in, out));
  for (const Copy& c : s.copies) {
    void *from = at(c.from, in, out), *to = at(c.to, in, out);
    if (from == to) {
      if (c.late) throw Error("CudaGraph: " + s.label + " overwrites an input that something else reads: give its output a buffer of its own");
      continue;
    }
    mem_->copy(to, from, static_cast<size_t>(c.bytes), stream);
    i[c.arg] = to;
  }
  if (s.module) return s.module->run_buffers(i, o, stream);
  i.insert(i.end(), o.begin(), o.end());
  i.push_back(s.scratch);
  if (const int rc = s.launch(i.data(), stream)) throw Error("CudaGraph: " + s.label + " failed (cudaError " + std::to_string(rc) + ")");
}

void CudaGraph::run_buffers(const std::vector<void*>& in, const std::vector<void*>& out, void* stream) {
  if (in.size() != ins_.size() || out.size() != outs_.size())
    throw Error("CudaGraph: run_buffers needs " + std::to_string(ins_.size()) + " inputs and " + std::to_string(outs_.size()) + " outputs");
  for (const Step& s : steps_) run_step(s, in, out, stream);
}

std::vector<Array> CudaGraph::run(const std::map<std::string, Array>& feeds) {
  if (own_out_.empty()) {
    for (const Info& i : ins_) own_in_.push_back(mem_->alloc(static_cast<size_t>(i.bytes)));
    for (const Info& o : outs_) own_out_.push_back(mem_->alloc(static_cast<size_t>(o.bytes)));
  }
  for (size_t k = 0; k < ins_.size(); k++) {
    const Info& x = ins_[k];
    auto f = feeds.find(x.name);
    if (f == feeds.end()) throw Error("CudaGraph: no value for input " + x.name);
    if (f->second.dtype != x.dtype || f->second.shape != x.shape)
      throw Error("CudaGraph: input " + x.name + " is " + name(x.dtype) + to_string(x.shape) + ", given " + name(f->second.dtype) + to_string(f->second.shape));
    const std::vector<unsigned char> raw = x.half ? raw16_of(f->second, 'h') : raw_of(f->second);
    mem_->write(own_in_[k], raw.data(), static_cast<size_t>(x.bytes));
  }
  run_buffers(own_in_, own_out_);
  mem_->sync();
  std::vector<Array> res;
  for (size_t k = 0; k < outs_.size(); k++) {
    const Info& x = outs_[k];
    std::vector<unsigned char> raw(static_cast<size_t>(x.bytes) + 8);
    mem_->read(raw.data(), own_out_[k], static_cast<size_t>(x.bytes));
    res.push_back(x.half ? array16_of(x.shape, raw.data(), 'h') : array_of(x.dtype, x.shape, raw.data()));
  }
  return res;
}

std::vector<std::pair<std::string, double>> CudaGraph::step_us(int iters) {
  if (own_out_.empty()) throw Error("CudaGraph: step_us needs a run() first");
  std::vector<std::pair<std::string, double>> res;
  for (const Step& s : steps_) {
    std::vector<double> ts;
    for (int i = 0; i < std::max(1, iters); i++) {
      const auto t0 = std::chrono::steady_clock::now();
      run_step(s, own_in_, own_out_, nullptr);
      mem_->sync();
      ts.push_back(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count());
    }
    std::sort(ts.begin(), ts.end());
    res.push_back({s.label, ts[ts.size() / 2]});
  }
  return res;
}

}  // namespace nfcuop
