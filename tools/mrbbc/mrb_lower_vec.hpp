// Loops over Arrays of Integers without tests (VEC_LOOPS; docs/notes/mrbbc-pathb.md, "Integer loops over Arrays, for the
// vectorizer"). Included by mrb_lower.cpp, after mrb_lower_plans.hpp.
//
// A counted `while i < n` loop whose body only reads and writes Arrays at i (or at i and a constant) and computes with
// + - * & | ^ (and << >> by a constant) on small integers tests, in the lowered code, the kind of each Array, the range
// of each index, the tag of each item and the overflow of each sum, on every iteration: each is a way out of the loop,
// and the code generator's vectorizer (tools/pathb-cg/vec.cpp) takes loops
// with one. vec_loops finds such a loop in the bytecode; emit_vec_loop writes, before its header, code that runs some of
// its iterations ahead and then falls into the header, which runs the rest as it always did:
//   - a guard, once: the counter and the bound are small integers, each Array is an Array (of no subclass with its own []
//     or []=; not frozen where it is written; with no unboxed Float item where it is read), and the count of iterations that
//     are in range of every Array;
//   - then chunks of at most kVecChunk iterations. Each chunk first computes everything with no store and no test, with
//     the tests gathered in three words (the `and` of the items read as operands: the tag bit; the `or` of each sum's
//     overflow sign; the `or` of each reduction term's range), and looks at them after the loop. Only when they are right
//     it runs the stores (a second loop) and commits the counter and the sums to their registers. A chunk whose tests
//     fail changes nothing, and the header's own code runs from there on, with its Bignums and its errors.
// Nothing here depends on the rest of the program: the guard tests at run time what the loop's own inline paths test
// (emit_ary_get, emit_ary_set, the small-integer fast paths), so it holds in an open module too.
//
// The bytes of Strings (getbyte, setbyte, bytesize at the counter) are taken as items are. A byte needs no test, and a
// tree of bytes and constants is bounded when the code is written: it is computed without tags, in 32 bits, which the
// code generator's vectorizer narrows to lanes of bytes.
//
// The block of an inline iterator (times, each, each_with_index ...) is read as such a loop's body too (vec_block_loops):
// its chunks come after mrbbc_it_begin and leave the iterator's slot where the iterator goes on.
//
// The last iteration is always left to the header's code, so the registers the body writes and the loop does not read
// first (temporaries, `x = a[i]`) hold after the loop what its last iteration gave them.

// (EVAL_ORDER: two of the helpers that number registers are never operands of one expression; each is a local first.)

bool g_vec_loops = true;
constexpr long long kVecChunk = 512;    // iterations a chunk
constexpr long long kVecMin = 8;        // fewer iterations than this are the header's
constexpr long long kVecShift = 30;     // the most a << or a >> shifts by
constexpr std::size_t kVecTerms = 8;    // terms of one reduction (kVecChunk * kVecTerms * the term's range < the word's)

struct VecNode {
  enum Kind { kIn, kConst, kElem, kByte, kLen, kAdd, kSub, kMul, kAnd, kOr, kXor, kShl, kShr, kCmp, kUnknown } kind = kUnknown;
  std::uint32_t reg = 0;  // kIn: the register read; kElem, kLen: the Array's register; kByte: the String's
  long long k = 0;        // kConst; kElem, kByte: the index is the counter plus this
  int a = -1, b = -1;     // an operator's operands
  // (kShl, kShr: b is a constant, 0 .. kVecShift)
  bool binary() const {
    return kind == kAdd || kind == kSub || kind == kMul || kind == kAnd || kind == kOr || kind == kXor || kind == kShl || kind == kShr;
  }
  int op = 0;             // kCmp: the opcode
};

struct VecLoop {
  std::size_t head = 0;                // the index of the loop's header
  std::uint32_t ind = 0;               // the counter's register
  bool le = false;                     // `i <= n`
  enum Bound { kBoundReg, kBoundConst, kBoundLen } bound = kBoundReg;  // a register, a constant, an Array's length
  long long bound_k = 0;
  int bound_slot = -1;                 // a block's: the bound is this value of the iterator's slot (a Range's last)
  int slot_kind = -1;                  // a block's: the kind the iterator's slot must hold (mrbbc_it_begin's st[9])
  int ret = -1;                        // map's block: the node of its value, stored at the counter in the slot's Array (value 7)
  std::map<std::uint32_t, int> slot_regs;  // a block's: a register that is a value of the slot (sum's accumulator, 7)
  std::map<std::uint32_t, std::uint32_t> up_regs;  // a block's: a register that is a local of the frame the creator, a block, was made in
  std::uint32_t bound_reg = 0;         // the register, or the Array's
  std::vector<VecNode> nodes;
  std::vector<std::uint32_t> arrays;   // the Arrays' registers, and the Strings'
  std::set<std::uint32_t> strs;        // those that are Strings (getbyte, setbyte, bytesize)
  std::vector<std::pair<std::uint32_t, int>> bstores;  // setbyte: (the String's register, the value's node)
  std::vector<long long> store_off, bstore_off;        // each store's index is the counter plus this
  std::map<std::uint32_t, std::pair<long long, long long>> span;  // an Array's or a String's lowest and highest such offset
  std::set<std::pair<std::uint32_t, std::uint32_t>> apart;        // two registers that must not hold one object (a read below a store)
  std::set<std::uint32_t> loaded, stored;
  std::map<std::uint32_t, std::string> sized;  // an Array asked its length -> by which name (size, length)
  std::vector<std::pair<std::uint32_t, int>> stores;  // (the Array's register, the value's node), in the body's order
  struct Red {
    std::uint32_t reg = 0;
    VecNode::Kind op = VecNode::kAdd;         // kAdd (sums and differences), kAnd, kOr or kXor
    std::vector<std::pair<bool, int>> terms;  // (subtracted, the node)
  };
  std::vector<Red> reds;
  std::set<int> ints;                  // the nodes that are operands of a sum or terms of a reduction: small integers
  std::vector<int> sums;               // every operator of the body but the counter's and the reductions' own: each is tested
  bool mul = false;                    // a product among them
  std::set<std::uint32_t> reads;       // every register the code before the header reads
};

// What a block's body is read with (vec_block_loops): the iterator counts, and gives the receiver's item.
struct VecSeed {
  std::uint32_t ind = 0;                // the counter's register (no register of the creator's or of the block's)
  std::vector<std::uint32_t> counters;  // the registers that hold the counter when the body starts
  bool item = false;                    // item_reg holds the receiver's item at the counter
  std::uint32_t item_reg = 0;
  std::uint32_t recv = 0;               // the receiver's register
  bool recv_ary = false;                // the receiver is an Array (its length is the bound)
  std::uint32_t own = 0;                // the registers from this one on are the block's own
  bool ret = false;                     // the block's value is stored (map): ret_reg is its register
  std::uint32_t ret_reg = 0;
  std::set<std::uint32_t> slots;        // registers past `own` that are values of the iterator's slot
};

// Reads the instructions h .. b - 1 as a loop's body: a `while` loop from its header to its jump back, or (seed) a block's
// body, where the loop is the iterator's. Fills l; false when the chunks cannot run it.
bool vec_scan(Shared &sh, VecLoop &l, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t h, std::size_t b,
              const VecSeed *seed) {
  auto target_of = [](const mrb::Insn &in) {
    return jump_target(in, s16(in.op == mrb::OP_JMP || in.op == mrb::OP_JMPUW ? in.args.at(0) : in.args.at(1)));
  };
  // MRBBC_VEC_STATS=1: each loop taken, and the instruction or the reason that leaves another out
  static const bool stats = std::getenv("MRBBC_VEC_STATS") != nullptr;
  auto note = [&](const std::string &why) {
    if (stats) std::fprintf(stderr, "vec_loops: the %s at pc %zu: %s\n", seed != nullptr ? "block" : "loop", insns[h].pc, why.c_str());
  };
  std::map<std::uint32_t, int> cur;        // a register -> the node of its value now
  std::map<std::uint32_t, int> in_node;    // a register read before the loop wrote it -> its kIn node
  auto node = [&](VecNode n) {
    l.nodes.push_back(n);
    return static_cast<int>(l.nodes.size()) - 1;
  };
  auto val = [&](std::uint32_t r) {
    if (const auto it = cur.find(r); it != cur.end()) return it->second;
    VecNode n;
    n.kind = VecNode::kIn;
    n.reg = r;
    return cur[r] = in_node[r] = node(n);
  };
  auto unknown = [&]() { return node(VecNode{}); };
  auto binary = [&](VecNode::Kind k, int x, int y) {
    VecNode n;
    n.kind = k;
    n.a = x;
    n.b = y;
    return node(n);
  };
  auto konst = [&](long long v) {
    VecNode n;
    n.kind = VecNode::kConst;
    n.k = v;
    return node(n);
  };
  int cond = -1;       // the node of the loop's test
  std::vector<int> idx_nodes;  // the nodes used as an index
  std::vector<std::pair<int, int>> idx_of;   // (the index's node, the kElem or kByte node read with it)
  std::vector<int> sidx, bsidx;              // the index's node of each store
  std::set<std::uint32_t> as_array;  // the registers indexed or sized as an Array
  bool ok = true;
  std::size_t stop = SIZE_MAX;
  if (seed != nullptr) {
    // a block's body: its parameters hold the counter, and the receiver's item at it
    for (std::uint32_t r : seed->counters) cur[r] = val(seed->ind);
    if (seed->item) {
      VecNode n;
      n.kind = VecNode::kElem;
      n.reg = seed->recv;
      cur[seed->item_reg] = node(n);
      idx_of.emplace_back(val(seed->ind), cur[seed->item_reg]);
    }
    if (seed->recv_ary) {
      as_array.insert(seed->recv);
      l.loaded.insert(seed->recv);
    }
  }
  for (std::size_t k = h; ok && k < b; ++k) {
    const mrb::Insn &in = insns[k];
    stop = k;
    const auto &x = in.args;
    long long v = 0;
    if (in.ext != 0) ok = false;
    else if (in.op == mrb::OP_NOP) continue;
    else if (in.op == mrb::OP_MOVE) cur[x.at(0)] = val(x.at(1));
    else if (loadi_value(in, v)) cur[x.at(0)] = konst(v);
    else if (in.op == mrb::OP_ADD || in.op == mrb::OP_SUB) {
      const int p = val(x.at(0)), q = val(x.at(0) + 1);
      cur[x.at(0)] = binary(in.op == mrb::OP_ADD ? VecNode::kAdd : VecNode::kSub, p, q);
    } else if (in.op == mrb::OP_ADDI || in.op == mrb::OP_SUBI || in.op == mrb::OP_ADDILV || in.op == mrb::OP_SUBILV) {
      const bool lv = in.op == mrb::OP_ADDILV || in.op == mrb::OP_SUBILV;
      const int p = val(x.at(0));
      cur[x.at(0)] = binary(in.op == mrb::OP_ADDI || in.op == mrb::OP_ADDILV ? VecNode::kAdd : VecNode::kSub, p, konst(x.at(lv ? 2 : 1)));
      if (lv) cur[x.at(1)] = unknown();  // (working space)
    } else if (in.op == mrb::OP_MUL && !g_no_mul_inline) {
      const int p = val(x.at(0)), q = val(x.at(0) + 1);
      cur[x.at(0)] = binary(VecNode::kMul, p, q);
    } else if (in.op == mrb::OP_SEND && (x.at(2) == 1 || x.at(2) == 2) && sym_at(irep, x.at(1), in.pc) == (x.at(2) == 1 ? "getbyte" : "setbyte")) {
      // String#getbyte and String#setbyte at the counter, where the name is the core's: the guard tests the String (of
      // no subclass; one that owns its bytes and is not frozen where it is written). A byte read after a store is not
      // taken (two registers may hold one String).
      const bool get = x.at(2) == 1;
      const int arr = val(x.at(0)), i = val(x.at(0) + 1);
      if (!ary_operand_core(sh, get ? "getbyte" : "setbyte") || l.nodes[arr].kind != VecNode::kIn) { ok = false; break; }
      if (get && (!l.stores.empty() || !l.bstores.empty())) { ok = false; break; }
      idx_nodes.push_back(i);
      const std::uint32_t sr = l.nodes[arr].reg;
      l.strs.insert(sr);
      if (get) {
        VecNode n;
        n.kind = VecNode::kByte;
        n.reg = sr;
        l.loaded.insert(sr);
        cur[x.at(0)] = node(n);
        idx_of.emplace_back(i, cur[x.at(0)]);
      } else {
        l.stored.insert(sr);
        bsidx.push_back(i);
        l.bstores.emplace_back(sr, val(x.at(0) + 2));
        cur[x.at(0)] = unknown();
      }
      cur[x.at(0) + x.at(2) + 1] = unknown();  // (the call's block register)
    } else if (in.op == mrb::OP_SEND && x.at(2) == 1) {
      // Integer's & | ^ where the name is the core's (a closed-world rule, ary_operand_core): the operands are tested
      // to be small integers
      const std::string name = sym_at(irep, x.at(1), in.pc);
      // (<< and >> by a constant of 0 .. kVecShift: the left operand is tested as theirs are, so it is no Array or String)
      const VecNode::Kind kd = name == "&" ? VecNode::kAnd : name == "|" ? VecNode::kOr : name == "^" ? VecNode::kXor
                               : name == "<<" ? VecNode::kShl : name == ">>" ? VecNode::kShr : VecNode::kUnknown;
      if (kd == VecNode::kUnknown || !ary_operand_core(sh, name)) { ok = false; break; }
      const int p = val(x.at(0)), q = val(x.at(0) + 1);
      if ((kd == VecNode::kShl || kd == VecNode::kShr) &&
          (l.nodes[q].kind != VecNode::kConst || l.nodes[q].k < 0 || l.nodes[q].k > kVecShift)) { ok = false; break; }
      cur[x.at(0)] = binary(kd, p, q);
      cur[x.at(0) + 2] = unknown();  // (the call's block register)
    } else if (in.op == mrb::OP_SEND0) {
      // an Array's size or length where the name is the core's: the guard tests the Array
      const std::string name = sym_at(irep, x.at(1), in.pc);
      const int arr = val(x.at(0));
      if ((name != "size" && name != "length" && name != "bytesize") || !ary_operand_core(sh, name) || l.nodes[arr].kind != VecNode::kIn) { ok = false; break; }
      if (name == "bytesize") l.strs.insert(l.nodes[arr].reg);
      else as_array.insert(l.nodes[arr].reg);
      const auto was = l.sized.find(l.nodes[arr].reg);
      if (was != l.sized.end() && was->second != name) { ok = false; break; }
      l.sized[l.nodes[arr].reg] = name;
      VecNode n;
      n.kind = VecNode::kLen;
      n.reg = l.nodes[arr].reg;
      cur[x.at(0)] = node(n);
      cur[x.at(0) + 1] = unknown();  // (the call's block register)
    } else if (in.op == mrb::OP_LT || in.op == mrb::OP_LE || in.op == mrb::OP_GT || in.op == mrb::OP_GE) {
      const int p = val(x.at(0)), q = val(x.at(0) + 1);
      const int n = binary(VecNode::kCmp, p, q);
      l.nodes[n].op = in.op;
      cur[x.at(0)] = n;
    } else if (in.op == mrb::OP_JMPNOT) {
      // the loop's one test, before anything is stored: out of the loop when it fails
      const std::size_t t = target_of(in);
      if (seed != nullptr || cond >= 0 || !l.stores.empty() || !l.bstores.empty() || t <= insns[b].pc) ok = false;
      cond = val(x.at(0));
    } else if (in.op == mrb::OP_GETIDX) {
      const int arr = val(x.at(0)), i = val(x.at(0) + 1);
      if (l.nodes[arr].kind != VecNode::kIn) { ok = false; break; }
      idx_nodes.push_back(i);
      const std::uint32_t ar = l.nodes[arr].reg;
      as_array.insert(ar);
      if (!l.bstores.empty()) { ok = false; break; }
      if (!l.stores.empty()) {
        // after a store: the value stored when the last store was into this register's Array, else an Array that may be
        // the one stored into
        if (l.stores.back().first != ar || sidx.back() != i) { ok = false; break; }
        cur[x.at(0)] = l.stores.back().second;
        continue;
      }
      VecNode n;
      n.kind = VecNode::kElem;
      n.reg = ar;
      l.loaded.insert(ar);
      cur[x.at(0)] = node(n);
      idx_of.emplace_back(i, cur[x.at(0)]);
    } else if (in.op == mrb::OP_SETIDX) {
      const int arr = val(x.at(0)), i = val(x.at(0) + 1), v2 = val(x.at(0) + 2);
      if (l.nodes[arr].kind != VecNode::kIn) { ok = false; break; }
      idx_nodes.push_back(i);
      as_array.insert(l.nodes[arr].reg);
      l.stored.insert(l.nodes[arr].reg);
      sidx.push_back(i);
      l.stores.emplace_back(l.nodes[arr].reg, v2);
      cur[x.at(0)] = unknown();  // (the store's value or the Array, by the path taken)
    } else {
      ok = false;
    }
  }
  if (!ok || (cond < 0 && seed == nullptr) || l.nodes.size() > 96) {
    note(!ok ? "an instruction the chunks do not run" + (stop != SIZE_MAX ? " (" + std::string(mrb::op_name(insns[stop].op)) + " at pc " + std::to_string(insns[stop].pc) + ")" : std::string())
             : cond < 0 && seed == nullptr ? "no test at its start" : "too long");
    return false;
  }

  // The counter: the register of every index, read at the header and one more after an iteration.
  auto is_in = [&](int n, std::uint32_t r) { return l.nodes[n].kind == VecNode::kIn && l.nodes[n].reg == r; };
  auto written = [&](std::uint32_t r) {
    const auto i = in_node.find(r);
    const auto c2 = cur.find(r);
    return i == in_node.end() ? c2 != cur.end() : c2->second != i->second;
  };
  int rhs = -1;
  if (seed != nullptr) {
    // (the counter and the bound are the iterator's; a register of the block's own that is read before it is written is
    // nil, or self)
    l.ind = seed->ind;
    if (seed->ret) l.ret = val(seed->ret_reg);
    for (const auto &rn : in_node) {
      if (rn.first >= seed->own && rn.first != seed->ind && seed->slots.count(rn.first) == 0) {
        note("a register of the block's own that is read first");
        return false;
      }
    }
  } else {
    const VecNode &cn = l.nodes[cond];
    if (cn.kind != VecNode::kCmp) return false;
    int lhs = cn.a, cop = cn.op;
    rhs = cn.b;
    if (cop == mrb::OP_GT || cop == mrb::OP_GE) {  // n > i
      std::swap(lhs, rhs);
      cop = cop == mrb::OP_GT ? mrb::OP_LT : mrb::OP_LE;
    }
    if (l.nodes[lhs].kind != VecNode::kIn) return false;
    l.ind = l.nodes[lhs].reg;
    l.le = cop == mrb::OP_LE;
    const auto f = cur.find(l.ind);
    const VecNode &fn = l.nodes[f->second];
    if (fn.kind != VecNode::kAdd || !is_in(fn.a, l.ind) || l.nodes[fn.b].kind != VecNode::kConst || l.nodes[fn.b].k != 1) return false;
  }
  // An index: the counter, or the counter and a constant (`a[i + 1]`, `a[i - 1]`). The guard keeps every such index in
  // range of its Array, so these sums are not tested.
  std::set<int> idx_sums;
  auto idx_off = [&](int n, long long &d) {
    d = 0;
    if (is_in(n, l.ind)) return true;
    const VecNode &m = l.nodes[n];
    if ((m.kind != VecNode::kAdd && m.kind != VecNode::kSub) || !is_in(m.a, l.ind) || l.nodes[m.b].kind != VecNode::kConst) return false;
    if (l.nodes[m.b].k < -1024 || l.nodes[m.b].k > 1024) return false;
    d = m.kind == VecNode::kAdd ? l.nodes[m.b].k : -l.nodes[m.b].k;
    idx_sums.insert(n);
    return true;
  };
  auto spans = [&](std::uint32_t r, long long d) {
    const auto f = l.span.find(r);
    if (f == l.span.end()) l.span[r] = {d, d};
    else f->second = {std::min(f->second.first, d), std::max(f->second.second, d)};
  };
  for (const auto &io : idx_of) {
    long long d = 0;
    ok = ok && idx_off(io.first, d);
    l.nodes[io.second].k = d;
    spans(l.nodes[io.second].reg, d);
  }
  for (std::size_t q = 0; ok && q < sidx.size(); ++q) {
    long long d = 0;
    ok = idx_off(sidx[q], d);
    l.store_off.push_back(d);
    spans(l.stores[q].first, d);
  }
  for (std::size_t q = 0; ok && q < bsidx.size(); ++q) {
    long long d = 0;
    ok = idx_off(bsidx[q], d);
    l.bstore_off.push_back(d);
    spans(l.bstores[q].first, d);
  }
  if (!ok) {
    note("an index that is not the counter, or the counter and a constant");
    return false;
  }
  // A read below a store of one object (`a[i] = a[i - 1] + 1`) reads what an earlier iteration stored, which the pass
  // that tests before anything is stored does not see: not taken for one register, and the guard tests that two
  // registers hold two objects.
  {
    std::vector<std::pair<std::uint32_t, long long>> rd, wr;
    for (const auto &io : idx_of) rd.emplace_back(l.nodes[io.second].reg, l.nodes[io.second].k);
    for (std::size_t q = 0; q < l.stores.size(); ++q) wr.emplace_back(l.stores[q].first, l.store_off[q]);
    for (std::size_t q = 0; q < l.bstores.size(); ++q) wr.emplace_back(l.bstores[q].first, l.bstore_off[q]);
    for (const auto &r : rd) {
      for (const auto &w : wr) {
        if (r.second >= w.second) continue;
        if (r.first == w.first) ok = false;
        else if (l.strs.count(r.first) == l.strs.count(w.first)) l.apart.insert({std::min(r.first, w.first), std::max(r.first, w.first)});
      }
    }
  }
  if (!ok) {
    note("a read of what an earlier iteration stored");
    return false;
  }
  if (seed != nullptr) {
    // (set by vec_block_loops)
  } else if (l.nodes[rhs].kind == VecNode::kConst) {
    l.bound = VecLoop::kBoundConst;
    l.bound_k = l.nodes[rhs].k;
  } else if (l.nodes[rhs].kind == VecNode::kLen) {
    l.bound = VecLoop::kBoundLen;
    l.bound_reg = l.nodes[rhs].reg;
  } else if (l.nodes[rhs].kind == VecNode::kIn && !written(l.nodes[rhs].reg) && l.nodes[rhs].reg != l.ind) {
    l.bound_reg = l.nodes[rhs].reg;
  } else {
    return false;
  }

  // Whether the tree of node n reads register r as the loop found it.
  std::function<bool(int, std::uint32_t)> reads_in = [&](int n, std::uint32_t r) {
    const VecNode &m = l.nodes[n];
    if (m.kind == VecNode::kIn) return m.reg == r;
    if (m.binary() || m.kind == VecNode::kCmp) return reads_in(m.a, r) || reads_in(m.b, r);
    return false;
  };
  // Whether node n is a value the code before the header can compute: sums of items, constants, the counter and
  // registers the loop does not write. `operand`: of a sum (a small integer).
  std::function<bool(int, bool)> plain = [&](int n, bool operand) {
    const VecNode &m = l.nodes[n];
    switch (m.kind) {
      case VecNode::kConst: case VecNode::kLen: case VecNode::kByte: return true;
      case VecNode::kElem: if (operand) l.ints.insert(n); return true;
      case VecNode::kIn:
        if (m.reg != l.ind && written(m.reg)) return false;
        if (operand) l.ints.insert(n);
        return true;
      case VecNode::kAdd: case VecNode::kSub: case VecNode::kMul: case VecNode::kAnd: case VecNode::kOr: case VecNode::kXor:
      case VecNode::kShl: case VecNode::kShr:
        return plain(m.a, true) && plain(m.b, true);
      default: return false;
    }
  };
  std::set<int> own = {cur.at(l.ind)};  // the sums of the counter, of the indexes and of the reductions' chains
  own.insert(idx_sums.begin(), idx_sums.end());
  // The registers the loop reads before it writes them: the counter, registers it does not write, and reductions
  // (`s = s + x - y`, `s = s ^ x`: the register's own value is the leftmost operand of a chain of sums and differences, or
  // of one of & | ^, and is read nowhere else).
  for (const auto &rn : in_node) {
    const std::uint32_t r = rn.first;
    if (r == l.ind || !written(r)) continue;
    VecLoop::Red red;
    red.reg = r;
    int n = cur.at(r);
    while (ok && !is_in(n, r)) {
      const VecNode &m = l.nodes[n];
      own.insert(n);
      const VecNode::Kind family = m.kind == VecNode::kSub ? VecNode::kAdd : m.kind;
      const bool chain = m.kind != VecNode::kMul && m.kind != VecNode::kShl && m.kind != VecNode::kShr;
      if (!m.binary() || !chain || (!red.terms.empty() && family != red.op)) {
        ok = false;
      } else if (m.kind != VecNode::kSub && reads_in(m.b, r) && !reads_in(m.a, r)) {  // x + s
        red.terms.emplace_back(false, m.a);
        n = m.b;
      } else if (!reads_in(m.b, r)) {
        red.terms.emplace_back(m.kind == VecNode::kSub, m.b);
        n = m.a;
      } else {
        ok = false;
      }
      red.op = family;
    }
    if (red.terms.empty() || red.terms.size() > kVecTerms) ok = false;
    for (const auto &t : red.terms) ok = ok && plain(t.second, true);
    l.reds.push_back(red);
  }
  for (const auto &s : l.stores) ok = ok && plain(s.second, false);
  if (l.ret >= 0) ok = ok && plain(l.ret, false);
  for (const auto &s : l.bstores) ok = ok && plain(s.second, true);  // (a byte is of a small integer)
  for (std::uint32_t r : l.strs) ok = ok && as_array.count(r) == 0;
  // (a reduction's register is read by its own chain alone)
  for (const VecLoop::Red &red : l.reds) {
    for (const auto &s : l.stores) ok = ok && !reads_in(s.second, red.reg);
    if (l.ret >= 0) ok = ok && !reads_in(l.ret, red.reg);
    for (const auto &s : l.bstores) ok = ok && !reads_in(s.second, red.reg);
    for (const VecLoop::Red &o : l.reds) {
      for (const auto &t : o.terms) ok = ok && !reads_in(t.second, red.reg);
    }
  }
  // Every other operator of the body runs in the chunks too, with its tests: one the loop only computes may still
  // raise or make a Bignum. A comparison but the loop's test is not taken.
  for (int n = 0; ok && n < static_cast<int>(l.nodes.size()); ++n) {
    const VecNode &m = l.nodes[n];
    if (m.kind == VecNode::kCmp) ok = n == cond;
    if (!m.binary() || own.count(n) != 0) continue;
    ok = plain(n, true);
    l.sums.push_back(n);
    l.mul = l.mul || m.kind == VecNode::kMul;
  }
  if (!ok || (l.stores.empty() && l.bstores.empty() && l.reds.empty() && l.ret < 0)) {
    note(ok ? "nothing stored or summed" : "a value the chunks cannot compute, or a register read that the loop writes");
    return false;
  }
  // the Arrays: registers the loop does not write
  for (std::uint32_t r : l.loaded) ok = ok && !written(r) && r != l.ind;
  for (std::uint32_t r : l.stored) ok = ok && !written(r) && r != l.ind;
  for (const auto &z : l.sized) ok = ok && !written(z.first) && z.first != l.ind;
  if (!ok) return false;
  std::set<std::uint32_t> arrs = l.loaded;
  arrs.insert(l.stored.begin(), l.stored.end());
  for (const auto &z : l.sized) arrs.insert(z.first);
  l.arrays.assign(arrs.begin(), arrs.end());
  if (l.arrays.empty() || l.arrays.size() > 6 || l.reds.size() > 4) {
    note("too many Arrays or sums");
    return false;
  }
  // every register read here
  l.reads.insert(l.ind);
  if (l.bound != VecLoop::kBoundConst && l.bound_slot < 0) l.reads.insert(l.bound_reg);
  l.reads.insert(l.arrays.begin(), l.arrays.end());
  for (const VecLoop::Red &red : l.reds) l.reads.insert(red.reg);
  for (const VecNode &m : l.nodes) {
    if (m.kind == VecNode::kIn && !written(m.reg)) l.reads.insert(m.reg);
  }
  note("taken");
  return true;
}


// Whether a body's loops are looked at.
bool vec_loops_on(Shared &sh, const mrb::Irep &irep) {
  if (!g_vec_loops || g_report != nullptr || !word_layout() || !ary_index_inline() || g_rc_heap || g_rc_counts) return false;
  return irep.catches.empty() && ary_index_plain(sh, "[]") && ary_index_plain(sh, "[]=");
}

// The loops of a body that emit_vec_loop takes, by their header's index.
std::map<std::size_t, VecLoop> vec_loops(Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns) {
  std::map<std::size_t, VecLoop> out;
  if (!vec_loops_on(sh, irep) || insns.empty()) return out;
  std::map<std::size_t, std::size_t> index;
  for (std::size_t i = 0; i < insns.size(); ++i) index[insns[i].pc] = i;
  auto target_of = [](const mrb::Insn &in) {
    return jump_target(in, s16(in.op == mrb::OP_JMP || in.op == mrb::OP_JMPUW ? in.args.at(0) : in.args.at(1)));
  };
  for (std::size_t b = 0; b < insns.size(); ++b) {
    const mrb::Insn &bk = insns[b];
    if (bk.op != mrb::OP_JMP) continue;
    const std::size_t hpc = target_of(bk);
    const auto hit = index.find(hpc);
    if (hpc >= bk.pc || hit == index.end()) continue;
    const std::size_t h = hit->second;
    if (h == 0 || b - h + 1 > 64 || out.count(h) != 0) continue;
    const mrb::Insn &prev = insns[h - 1];
    if (is_jump_op(prev.op) || ends_op(prev.op) || prev.op == mrb::OP_ENTER || ext_prefix(prev) || prev.op == mrb::OP_ERR) continue;

    VecLoop l;
    l.head = h;
    if (vec_scan(sh, l, irep, insns, h, b, nullptr)) out[h] = l;
  }
  return out;
}

// The block of an inline iterator (iter_inline_sites) read as a loop's body: `n.times { |i| c[i] = a[i] + b[i] }`,
// `a.each_with_index { |x, i| s += x * b[i] }`, `a.each { |x| s += x }`, `a.each_index`, `m.upto(n)` and
// `(m...n).each { |i| }`. The body is one run of instructions that ends in its RETURN; the creator's locals it reads
// and sets (GETUPVAR and SETUPVAR of level 0) are registers of the creator, as a `while` loop's are; its parameters are
// the counter and the receiver's item. emit_vec_loop writes the chunks after mrbbc_it_begin took the receiver: they
// start at the slot's next index and leave it where the iterator goes on, which calls the block for the rest (the last
// iteration always). a: the receiver's register. Each of an Array and each of a Range are two loops; the kind the slot
// holds tells them apart.
std::vector<VecLoop> vec_block_loops(Shared &sh, const mrb::Irep &irep, const IterSite &s, unsigned a, bool in_block) {
  std::vector<VecLoop> out;
  if (!vec_loops_on(sh, irep) || s.body == nullptr || !s.body->catches.empty() || !s.vext.empty()) return out;
  const int kind = s.kind;
  if (kind != kItTimes && kind != kItUpto && kind != kItEach && kind != kItEachWithIndex && kind != kItEachIndex && kind != kItMap &&
      kind != kItSum && kind != kItInject && kind != kItInjectInit) return out;
  const bool inject = kind == kItInject || kind == kItInjectInit;
  if (s.nargs != (kind == kItUpto || kind == kItInjectInit ? 1U : 0U)) return out;  // (sum of a start value is the runtime's)
  Params lp;
  if (!body_params(*s.body, lp) || lp.opt != 0 || lp.rest != 0 || lp.post != 0 || lp.kd != 0 || lp.kdict || lp.blk) return out;
  if (lp.req != (kind == kItEachWithIndex || inject ? 2 : 1)) return out;
  const std::vector<mrb::Insn> &body = decode_lowered(*s.body);
  if (body.size() < 2 || body.size() > 66 || body.back().op != mrb::OP_RETURN || body.back().ext != 0) return out;
  // the body with the block's registers after the creator's, and its upvars as moves
  const std::uint32_t own = static_cast<std::uint32_t>(irep.nregs) + 4;
  std::vector<mrb::Insn> ins(body.begin(), body.end() - 1);
  const std::uint32_t ret_reg = body.back().args.at(0) + own;
  // sum's accumulator (the slot's value 7) as a register, and the block's value added to it: a reduction
  const std::uint32_t acc = own + static_cast<std::uint32_t>(s.body->nregs) + 12;
  auto synth = [&](int op, std::uint32_t x, std::uint32_t y) {
    mrb::Insn in = body.back();
    in.op = op;
    in.args.clear();
    in.args.push_back(x);
    if (op == mrb::OP_MOVE) in.args.push_back(y);
    ins.push_back(in);
  };
  // inject's accumulator is the block's first parameter at each call, and the block's value after it
  if (inject) synth(mrb::OP_MOVE, acc, ret_reg);
  if (kind == kItSum) {
    synth(mrb::OP_MOVE, acc + 2, acc);
    synth(mrb::OP_MOVE, acc + 3, ret_reg);
    synth(mrb::OP_ADD, acc + 2, 0);
    synth(mrb::OP_MOVE, acc, acc + 2);
  }
  std::map<std::uint32_t, std::uint32_t> ups;
  for (std::size_t q = 1; q + 1 < body.size(); ++q) {
    mrb::Insn &in = ins[q];
    long long v = 0;
    if (in.ext != 0) return out;
    if (in.op == mrb::OP_GETUPVAR || in.op == mrb::OP_SETUPVAR) {
      // level 0 is the creator's register; level 1, where the creator is a block, a local of the frame it was made in
      // (its %3, as its own GETUPVAR of level 0 reads it), a register after the others here
      const bool outer = in_block && in.args.at(2) == 1 && in.args.at(1) < 4096;
      if (!outer && (in.args.at(2) != 0 || in.args.at(1) >= irep.nregs)) return out;
      const std::uint32_t mine = in.args[0] + own, up = outer ? acc + 8 + in.args[1] : in.args[1];
      if (outer) ups[up] = in.args[1];
      in.args[0] = in.op == mrb::OP_GETUPVAR ? mine : up;
      in.args[1] = in.op == mrb::OP_GETUPVAR ? up : mine;
      in.args[2] = 0;
      in.op = mrb::OP_MOVE;
    } else if (in.op == mrb::OP_MOVE || in.op == mrb::OP_ADDILV || in.op == mrb::OP_SUBILV) {
      in.args.at(0) += own;
      in.args.at(1) += own;
    } else if (in.op == mrb::OP_NOP) {
    } else if (loadi_value(in, v) || in.op == mrb::OP_ADD || in.op == mrb::OP_SUB || in.op == mrb::OP_MUL || in.op == mrb::OP_ADDI ||
               in.op == mrb::OP_SUBI || in.op == mrb::OP_SEND || in.op == mrb::OP_SEND0 || in.op == mrb::OP_GETIDX ||
               in.op == mrb::OP_SETIDX) {
      in.args.at(0) += own;
    } else {
      static const bool stats = std::getenv("MRBBC_VEC_STATS") != nullptr;
      if (stats) {
        std::fprintf(stderr, "vec_loops: the block at pc %zu: an instruction the chunks do not run (%s at pc %zu)\n", ins[1].pc,
                     mrb::op_name(in.op), in.pc);
      }
      return out;
    }
  }
  if (inject) {
    synth(mrb::OP_MOVE, own + 1, acc);
    std::rotate(ins.begin() + 1, ins.end() - 1, ins.end());
  }
  // (0: each, map, sum or inject of an Array, where the block's parameter is the item; 1: the parameter is the counter,
  // as for a Range, whose map, sum and inject give the slot the kind with the runtime's IT_SRC_RANGE, 64)
  const bool ranged = kind == kItEach || kind == kItMap || kind == kItSum || inject;
  const std::uint32_t par = own + (inject ? 2 : 1);  // the parameter that is the item or the counter
  for (int form = ranged ? 0 : 1; form < 2; ++form) {
    VecSeed seed;
    seed.own = own;
    seed.ind = own + static_cast<std::uint32_t>(s.body->nregs) + 8;
    seed.recv = a;
    VecLoop l;
    l.up_regs = ups;
    for (const auto &up : ups) seed.slots.insert(up.first);
    if (kind == kItTimes || kind == kItUpto || (ranged && form == 1)) {
      seed.counters.push_back(par);
      l.bound = VecLoop::kBoundReg;
      l.bound_reg = kind == kItUpto ? a + 1 : a;
      l.le = kind != kItTimes;
      if (ranged) l.bound_slot = 1;  // (a Range's last Integer, as mrbbc_it_begin set it)
      l.slot_kind = kind == kItEach ? kItRangeEach : ranged ? kind | 64 : kind;
      // (map's Array is as long as the counter only for a Range from 0: the guard tests it)
      if (kind == kItMap) seed.ret = true, seed.ret_reg = ret_reg;
      if (kind == kItSum || inject) seed.slots.insert(acc), l.slot_regs[acc] = 7;
    } else {
      seed.recv_ary = true;
      l.bound = VecLoop::kBoundLen;
      l.bound_reg = a;
      l.slot_kind = kind;
      if (kind == kItMap) seed.ret = true, seed.ret_reg = ret_reg;
      if (kind == kItSum || inject) seed.slots.insert(acc), l.slot_regs[acc] = 7;
      if (kind == kItEachIndex) seed.counters.push_back(own + 1);
      else seed.item = true, seed.item_reg = par;
      if (kind == kItEachWithIndex) seed.counters.push_back(own + 2);
    }
    if (vec_scan(sh, l, *s.body, ins, 1, ins.size(), &seed)) out.push_back(l);
  }
  return out;
}

// The code before the header of a loop of vec_loops (see the head of this file). flags: the registers that are unboxed
// Float locals (lower_irep's flt_local), whose slot is not their value while the flag is set. slot: of a block's loop (vec_block_loops), the
// iterator's slot, whose value 2 is the counter.
void emit_vec_loop(Ctx &c, Shared &sh, const VecLoop &l, const std::map<std::uint32_t, std::string> &flags,
                   const std::string &slot = std::string()) {
  const std::string wt = wty(), pt = "(ptr unsigned_char)", u = c.uniq();
  const int bits = g_value_bytes * 8;
  auto let = [&](const std::string &type, const std::string &expr) {
    const std::string r = c.fresh();
    c.line("(let " + r + " " + type + " " + expr + ")");
    return r;
  };
  auto k = [&](long long v) { return wconst(v); };
  auto op = [&](const char *name, const std::string &x, const std::string &y) { return let(wt, "(" + std::string(name) + " " + wt + " " + x + " " + y + ")"); };
  // (the IR has lt, le, eq and ne: ge.s and gt.s are le.s and lt.s the other way round)
  auto cmp = [&](const std::string &name, const std::string &x, const std::string &y) {
    if (name == "ge.s") return let("bool", "(le.s " + wt + " " + y + " " + x + ")");
    if (name == "gt.s") return let("bool", "(lt.s " + wt + " " + y + " " + x + ")");
    return let("bool", "(" + name + " " + wt + " " + x + " " + y + ")");
  };
  auto set = [&](const std::string &var, const std::string &x) { c.line("(set " + var + " " + x + ")"); };
  const std::string vx = "\"vx" + u + "\"", vc = "\"vc" + u + "\"";
  // a word as an int (which a word is where it has 32 bits: the IR has no conversion of a type into itself)
  auto word_int = [&](const std::string &x) { return wt == "int" ? x : let("int", "(iconv int " + x + ")"); };
  auto slot_at = [&](int q) { return let(pt, "(offset " + slot + " " + num(static_cast<long long>(kV()) * q) + ")"); };
  // a register's place: the creator's, or a value of the iterator's slot
  auto reg_at = [&](std::uint32_t r) {
    const auto f = l.slot_regs.find(r);
    if (f != l.slot_regs.end()) return slot_at(f->second);
    const auto up = l.up_regs.find(r);
    if (up != l.up_regs.end()) return let(pt, "(offset %3 " + num(kV() * static_cast<long long>(up->second)) + ")");
    return c.reg(r);
  };

  // Ranges. A byte is 0..255, so an operator on bytes, constants, the counter and registers of 32 bits (those in the tree
  // of a byte stored: the guard tests them) has a result the lowering can bound: below 2^60 it is a small integer whatever
  // the operands, needs no test, and is computed without its tag (`raw`), which is what the code generator's lanes of
  // bytes want.
  std::set<std::uint32_t> narrow_regs;
  {
    std::function<void(int)> leaves = [&](int n) {
      const VecNode &nd = l.nodes[n];
      if (nd.kind == VecNode::kIn && nd.reg != l.ind) narrow_regs.insert(nd.reg);
      if (nd.binary()) { leaves(nd.a); leaves(nd.b); }
    };
    for (const auto &st : l.bstores) leaves(st.second);
  }
  const long double kHuge = 1e30L, kExact = 1152921504606846976.0L;  // 2^60
  std::vector<long double> bound(l.nodes.size(), kHuge);
  for (std::size_t n = 0; n < l.nodes.size(); ++n) {  // (operands come before their operator)
    const VecNode &nd = l.nodes[n];
    if (nd.kind == VecNode::kByte) bound[n] = 255;
    else if (nd.kind == VecNode::kConst) bound[n] = nd.k < 0 ? -static_cast<long double>(nd.k) : static_cast<long double>(nd.k);
    else if (nd.kind == VecNode::kIn && nd.reg == l.ind) bound[n] = 4611686018427387904.0L;  // (2^62)
    else if (nd.kind == VecNode::kLen) bound[n] = 4611686018427387904.0L;
    else if (nd.kind == VecNode::kIn && narrow_regs.count(nd.reg) != 0) bound[n] = 4294967296.0L;
    else if (nd.binary()) {
      const long double x = bound[nd.a], y = bound[nd.b];
      bound[n] = nd.kind == VecNode::kMul ? x * y : nd.kind == VecNode::kAdd || nd.kind == VecNode::kSub ? x + y
                 : nd.kind == VecNode::kShl ? x * static_cast<long double>(1LL << l.nodes[nd.b].k) : nd.kind == VecNode::kShr ? x
                 : 2 * (x > y ? x : y) + 1;
    }
  }
  auto exact = [&](int n) { return bits == 64 && l.nodes[n].kind != VecNode::kElem && l.nodes[n].kind != VecNode::kCmp && l.nodes[n].kind != VecNode::kUnknown && bound[n] < kExact; };

  // The guard. What the chunks read is set in its innermost block: the count of iterations, the counter, the registers'
  // words and the Arrays' items.
  const std::string count = let(wt, k(0)), first = let(wt, k(0));
  std::map<std::uint32_t, std::string> items, words, lens;
  for (std::uint32_t r : l.arrays) items[r] = let(pt, "(offset " + reg_at(r) + " 0)");
  const std::string ret_items = l.ret >= 0 ? let(pt, "(offset " + slot + " 0)") : std::string();
  const std::string ret_len = l.ret >= 0 ? let("(ptr " + wt + ")", "(offset " + slot + " 0)") : std::string();
  for (const auto &z : l.sized) lens[z.first] = let(wt, k(0));
  for (const VecNode &m : l.nodes) {
    if (m.kind == VecNode::kIn && m.reg != l.ind && l.reads.count(m.reg) != 0 && words.count(m.reg) == 0) words[m.reg] = let(wt, k(0));
  }
  {
    int opened = 0;
    const std::string go = let("bool", "(const bool 1)");
    for (std::uint32_t r : l.reads) {
      if (const auto f = flags.find(r); f != flags.end()) c.line("(if " + f->second + " (then (set " + go + " (const bool 0))))");
    }
    c.line("(if " + go + " (then");
    ++opened;
    if (!slot.empty()) {
      // the iterator of this kind (each of an Array or of a Range; a Hash's each is another)
      const std::string kw = load_word(c, slot_at(9));
      c.line("(if " + cmp("eq", kw, k(small_word(l.slot_kind))) + " (then");
      ++opened;
    }
    const std::string i0 = open_if_index(c, slot.empty() ? reg_at(l.ind) : slot_at(2), opened);
    c.line("(if " + cmp("ge.s", i0, k(0)) + " (then");
    ++opened;
    // the iterations in range of every Array
    const std::string room = let(wt, k(small_max()));
    std::map<std::uint32_t, std::string> got_len;
    std::map<std::uint32_t, std::string> got_items;
    std::vector<std::string> ascii;  // the cached answers about the bytes of the Strings written (MStr.ascii_len)
    std::string got_ret, got_ret_len;
    auto note_room = [&](std::uint32_t r, const std::string &p) {
      const std::string lp = let("(ptr " + wt + ")", "(offset " + p + " 0)"), len = let(wt, "(load " + wt + " " + lp + ")");
      got_len[r] = len;
      // (the indexes are the counter plus lo..hi: none below 0, which would count from the end, and none past the end)
      const auto sp = l.span.find(r);
      const long long lo = sp == l.span.end() ? 0 : sp->second.first, hi = sp == l.span.end() ? 0 : sp->second.second;
      std::string avail = op("wsub", len, i0);
      if (hi != 0) avail = op("wsub", avail, k(hi));
      c.line("(if " + cmp("lt.s", avail, room) + " (then (set " + room + " " + avail + ")))");
      if (lo < 0) c.line("(if " + cmp("lt.s", i0, k(-lo)) + " (then (set " + room + " " + k(0) + ")))");
      const std::string ipp = let("(ptr " + pt + ")", "(offset " + p + " " + num(2 * g_pointer_bytes) + ")");
      got_items[r] = let(pt, "(load " + pt + " " + ipp + ")");
    };
    for (std::uint32_t r : l.arrays) {
      if (l.strs.count(r) != 0) {
        // a String of no program subclass (MStr.sub, as emit_str_word reads it); where it is written, one that is neither
        // frozen nor static and owns its bytes (emit_str_setbyte)
        const std::string p = open_if_kind(c, reg_at(r), kGcStr, kTagStr, opened);
        const std::string sp = let(pt, "(offset " + p + " " + num(3 * g_pointer_bytes + 1) + ")");
        const std::string sub = let("unsigned_char", "(load unsigned_char " + sp + ")");
        c.line("(if " + let("bool", "(eq unsigned_char " + sub + " (const unsigned_char 0))") + " (then");
        ++opened;
        if (l.stored.count(r) != 0) {
          const std::string fp = let(pt, "(offset " + p + " -" + std::to_string(kFlagsBeforeObject) + ")");
          const std::string f = let("unsigned_char", "(load unsigned_char " + fp + ")");
          const std::string fm = let("unsigned_char", "(and unsigned_char " + f + " (const unsigned_char 34))");
          c.line("(if " + let("bool", "(eq unsigned_char " + fm + " (const unsigned_char 0))") + " (then");
          ++opened;
          const std::string cp = let("(ptr " + wt + ")", "(offset " + p + " " + num(g_pointer_bytes) + ")");
          const std::string cap = let(wt, "(load " + wt + " " + cp + ")");
          c.line("(if " + cmp("ne", cap, k(0)) + " (then");
          ++opened;
          ascii.push_back(let("(ptr " + wt + ")", "(offset " + p + " " + num(4 * g_pointer_bytes) + ")"));
        }
        note_room(r, p);
        continue;
      }
      const std::string p = open_if_ary(c, reg_at(r), opened);
      if (l.loaded.count(r) != 0) ary_index_core(c, sh, "[]", p, opened);
      if (l.stored.count(r) != 0) ary_index_core(c, sh, "[]=", p, opened);
      // not frozen where it is written (bit 1); no unboxed Float item where it is read (bit 4, the fitems bit)
      const int mask = (l.stored.count(r) != 0 ? 2 : 0) | (l.loaded.count(r) != 0 ? 16 : 0);
      const std::string fp = let(pt, "(offset " + p + " -" + std::to_string(kFlagsBeforeObject) + ")");
      const std::string f = let("unsigned_char", "(load unsigned_char " + fp + ")");
      const std::string fm = let("unsigned_char", "(and unsigned_char " + f + " (const unsigned_char " + num(mask) + "))");
      c.line("(if " + let("bool", "(eq unsigned_char " + fm + " (const unsigned_char 0))") + " (then");
      ++opened;
      if (const auto z = l.sized.find(r); z != l.sized.end()) ary_index_core(c, sh, z->second, p, opened);
      note_room(r, p);
    }
    // map's Array (the slot's value 7, which mrbbc_it_begin made with room for the receiver's items): as long as the
    // counter, and with room for the chunks' items
    if (l.ret >= 0) {
      const std::string rp = open_if_ary(c, slot_at(7), opened);
      const std::string rl = let(wt, "(load " + wt + " " + let("(ptr " + wt + ")", "(offset " + rp + " 0)") + ")");
      c.line("(if " + cmp("eq", rl, i0) + " (then");
      ++opened;
      const std::string rc = let(wt, "(load " + wt + " " + let("(ptr " + wt + ")", "(offset " + rp + " " + num(g_pointer_bytes) + ")") + ")");
      const std::string avail = op("wsub", rc, i0);
      c.line("(if " + cmp("lt.s", avail, room) + " (then (set " + room + " " + avail + ")))");
      const std::string ipp = let("(ptr " + pt + ")", "(offset " + rp + " " + num(2 * g_pointer_bytes) + ")");
      got_ret = let(pt, "(load " + pt + " " + ipp + ")");
      got_ret_len = let("(ptr " + wt + ")", "(offset " + rp + " 0)");
    }
    // two registers that must hold two objects
    for (const auto &ap : l.apart) {
      const std::string x = load_word(c, reg_at(ap.first)), y = load_word(c, reg_at(ap.second));
      c.line("(if " + cmp("ne", x, y) + " (then");
      ++opened;
    }
    // the iterations left but the last (two values of the small range: the difference does not wrap)
    const std::string n = l.bound == VecLoop::kBoundConst ? k(l.bound_k) : l.bound == VecLoop::kBoundLen ? got_len.at(l.bound_reg)
                          : open_if_index(c, l.bound_slot >= 0 ? slot_at(l.bound_slot) : reg_at(l.bound_reg), opened);
    const std::string left = op("wsub", n, i0), most = op("wadd", left, k(l.le ? 0 : -1));
    c.line("(if " + cmp("lt.s", most, room) + " (then (set " + room + " " + most + ")))");
    // the registers that are operands: small integers
    std::set<std::uint32_t> int_regs;
    for (int n2 : l.ints) {
      if (l.nodes[n2].kind == VecNode::kIn && l.nodes[n2].reg != l.ind) int_regs.insert(l.nodes[n2].reg);
    }
    std::map<std::uint32_t, std::string> got;
    for (const auto &w : words) {
      const std::string x = load_word(c, reg_at(w.first));
      if (int_regs.count(w.first) != 0) {
        c.line("(if " + word_is_int(c, x) + " (then");
        ++opened;
      }
      if (bits == 64 && narrow_regs.count(w.first) != 0) {  // (a word of 32 bits and the tag; a narrower word is one)
        const std::string up = op("wadd", x, k(1LL << 33));
        c.line("(if " + let("bool", "(lt.u " + wt + " " + up + " " + k(1LL << 34) + ")") + " (then");
        ++opened;
      }
      got[w.first] = x;
    }
    for (const auto &z : l.sized) set(lens.at(z.first), got_len.at(z.first));
    for (const auto &w : got) set(words.at(w.first), w.second);
    for (const auto &w : got_items) set(items.at(w.first), w.second);
    if (l.ret >= 0) {
      set(ret_items, got_ret);
      set(ret_len, got_ret_len);
    }
    set(first, i0);
    set(count, room);
    // (as check_mutable does before a write; only where chunks will run)
    if (!ascii.empty()) {
      c.line("(if " + cmp("ge.s", room, k(kVecMin)) + " (then");
      for (const std::string &ap : ascii) c.line("(store " + wt + " " + ap + " " + k(0) + ")");
      c.line("))");
    }
    close_ifs(c, opened);
  }
  c.line("(if " + cmp("ge.s", count, k(kVecMin)) + " (then) (else (goto " + vx + ")))");

  // The chunks.
  const std::string done = let(wt, k(0));
  c.line("(label " + vc + ")");
  const std::string left = op("wsub", count, done);
  c.line("(if " + cmp("gt.s", left, k(0)) + " (then) (else (goto " + vx + ")))");
  const std::string m = let(wt, "(wadd " + wt + " " + left + " " + k(0) + ")");
  c.line("(if " + cmp("gt.s", left, k(kVecChunk)) + " (then (set " + m + " " + k(kVecChunk) + ")))");
  const std::string base = op("wadd", first, done), boff = op("wmul", base, k(g_value_bytes));
  std::map<std::uint32_t, std::string> at;  // an Array's items of this chunk
  for (std::uint32_t r : l.arrays) at[r] = let(pt, "(offset " + items.at(r) + " " + (l.strs.count(r) != 0 ? base : boff) + ")");
  const std::string ret_at = l.ret >= 0 ? let(pt, "(offset " + ret_items + " " + boff + ")") : std::string();
  // a reduction's register: a small integer with room for the chunk's terms (a quarter of the word's range)
  std::vector<std::string> red_w;
  for (const VecLoop::Red &red : l.reds) {
    const std::string w = load_word(c, reg_at(red.reg));
    c.line("(if " + word_is_int(c, w) + " (then) (else (goto " + vx + ")))");
    if (red.op == VecNode::kAdd) {
      const std::string sh2 = op("wadd", w, k(1LL << (bits - 2)));
      c.line("(if " + cmp("ge.s", sh2, k(0)) + " (then) (else (goto " + vx + ")))");
    }
    red_w.push_back(w);
  }

  // a reduction of exact terms below 2^18: gathered in 32 bits (512 iterations of 8 terms stay below 2^30)
  std::vector<bool> red_raw;
  for (const VecLoop::Red &red : l.reds) {
    bool all = true;
    for (const auto &t : red.terms) all = all && exact(t.second) && bound[t.second] < 262144.0L;
    red_raw.push_back(all);
  }

  // One pass over the chunk. check: the first, which gathers the tests and the reductions and stores nothing.
  std::string t_and, t_or, t_rng, t_mul;
  std::vector<std::string> acc;
  auto pass = [&](bool check, const char *tag) {
    const std::string top = "\"" + std::string(tag) + u + "\"", j = let(wt, k(0));
    c.line("(label " + top + ")");
    c.line("(if " + cmp("lt.s", j, m) + " (then");
    std::string off_reg;  // (j in bytes, where an Array is indexed)
    auto off_of = [&]() {
      if (off_reg.empty()) off_reg = op("wmul", j, k(g_value_bytes));
      return off_reg;
    };
    std::map<int, std::string> memo, rmemo;
    // the integer of an exact node, without its tag; narrow: in 32 bits (the low bits of it, which are all of it for a
    // node below 2^31, and all that a byte stored keeps), the width the code generator's lanes of bytes start from
    std::map<int, std::string> nmemo;
    std::function<std::string(int, bool)> raw_as = [&](int n, bool narrow) -> std::string {
      std::map<int, std::string> &mm = narrow ? nmemo : rmemo;
      if (const auto it = mm.find(n); it != mm.end()) return it->second;
      const std::string ty = narrow ? "int" : wt;
      auto cast = [&](const std::string &x) { return narrow ? word_int(x) : x; };
      const VecNode &nd = l.nodes[n];
      std::string r;
      if (nd.kind == VecNode::kConst) {
        r = narrow ? "(const int " + num(static_cast<std::int32_t>(static_cast<std::uint32_t>(static_cast<std::uint64_t>(nd.k)))) + ")" : k(nd.k);
      } else if (nd.kind == VecNode::kIn && nd.reg == l.ind) {
        r = cast(op("wadd", base, j));
      } else if (nd.kind == VecNode::kIn) {
        r = cast(op("cshr", words.at(nd.reg), k(1)));
      } else if (nd.kind == VecNode::kLen) {
        r = cast(lens.at(nd.reg));
      } else if (nd.kind == VecNode::kByte) {
        const std::string e = let(pt, "(offset " + at.at(nd.reg) + " " + (nd.k != 0 ? op("wadd", j, k(nd.k)) : j) + ")");
        const std::string b = let("unsigned_char", "(load unsigned_char " + e + ")");
        r = let(ty, "(iconv " + ty + " " + b + ")");
      } else if (nd.kind == VecNode::kShl || nd.kind == VecNode::kShr) {
        // (the low 32 bits of x >> k are those of x's own only where x is below 2^31)
        const bool wide = narrow && nd.kind == VecNode::kShr && bound[nd.a] >= 2147483648.0L;
        const std::string x = raw_as(nd.a, narrow && !wide), sty = wide ? wt : ty;
        const std::string by = "(const " + sty + " " + num(l.nodes[nd.b].k) + ")";
        r = let(sty, "(" + std::string(nd.kind == VecNode::kShl ? "wshl" : "cshr") + " " + sty + " " + x + " " + by + ")");
        if (wide) r = cast(r);
      } else {
        const std::string x = raw_as(nd.a, narrow), y = raw_as(nd.b, narrow);
        const char *name = nd.kind == VecNode::kAdd ? "wadd" : nd.kind == VecNode::kSub ? "wsub" : nd.kind == VecNode::kMul ? "wmul" : nd.kind == VecNode::kAnd ? "and"
                           : nd.kind == VecNode::kOr ? "or" : "xor";
        r = let(ty, "(" + std::string(name) + " " + ty + " " + x + " " + y + ")");
      }
      return mm[n] = r;
    };
    auto raw = [&](int n) { return raw_as(n, false); };
    std::function<std::string(int)> value = [&](int n) -> std::string {
      if (const auto it = memo.find(n); it != memo.end()) return it->second;
      const VecNode &nd = l.nodes[n];
      std::string r;
      if ((nd.binary() || nd.kind == VecNode::kByte) && exact(n)) {
        const std::string v = raw(n), twice = op("wadd", v, v);
        r = op("wadd", twice, k(1));
      } else if (nd.kind == VecNode::kConst) {
        r = k(small_word(nd.k));
      } else if (nd.kind == VecNode::kIn && nd.reg == l.ind) {
        r = op("wadd", op("wmul", op("wadd", base, j), k(2)), k(1));
      } else if (nd.kind == VecNode::kIn) {
        r = words.at(nd.reg);
      } else if (nd.kind == VecNode::kLen) {
        r = op("wadd", op("wmul", lens.at(nd.reg), k(2)), k(1));
      } else if (nd.kind == VecNode::kElem) {
        const std::string e = let("(ptr " + wt + ")", "(offset " + at.at(nd.reg) + " " + (nd.k != 0 ? op("wadd", off_of(), k(nd.k * g_value_bytes)) : off_of()) + ")");
        r = let(wt, "(load " + wt + " " + e + ")");
        if (check && l.ints.count(n) != 0) set(t_and, op("and", t_and, r));
      } else if (nd.kind == VecNode::kByte) {  // (a layout whose word is not 64 bits)
        const std::string v = raw(n), twice = op("wadd", v, v);
        r = op("wadd", twice, k(1));
      } else {
        // words of small integers: x + y - 1 and x - y + 1; a sum overflows when its sign differs from both operands'
        const std::string x = value(nd.a);
        if (nd.kind == VecNode::kShr) {
          // floor(v / 2^k): the word shifted, with the tag put back (the bit under it is v's)
          memo[n] = op("or", op("cshr", x, k(l.nodes[nd.b].k)), k(1));
          return memo[n];
        }
        if (nd.kind == VecNode::kShl) {
          // 2v << k, which is a small integer's word when shifting it back gives 2v again: the difference d is 0 then,
          // and d | -d has no sign
          const std::string by = k(l.nodes[nd.b].k), t = op("wsub", x, k(1)), up = op("wshl", t, by);
          if (check) {
            const std::string d = op("xor", op("cshr", up, by), t);
            set(t_or, op("or", t_or, op("or", d, op("wsub", k(0), d))));
          }
          memo[n] = op("wadd", up, k(1));
          return memo[n];
        }
        const std::string y = value(nd.b);
        if (nd.kind == VecNode::kAnd) {
          r = op("and", x, y);
        } else if (nd.kind == VecNode::kOr) {
          r = op("or", x, y);
        } else if (nd.kind == VecNode::kXor) {
          r = op("or", op("xor", x, y), k(1));
        } else if (nd.kind == VecNode::kMul) {
          // 2a * b + 1, of factors whose words are in half the word (t_mul gathers each one's range), so the product is
          // a small integer
          if (check) {
            set(t_mul, op("or", t_mul, op("wadd", x, k(1LL << (bits / 2 - 1)))));
            set(t_mul, op("or", t_mul, op("wadd", y, k(1LL << (bits / 2 - 1)))));
          }
          const std::string twice = op("wsub", x, k(1)), half = op("cshr", y, k(1));
          r = op("wadd", op("wmul", twice, half), k(1));
        } else if (nd.kind == VecNode::kAdd) {
          const std::string t = op("wsub", x, k(1));
          r = op("wadd", t, y);
          if (check) {
            const std::string p = op("xor", t, r), q = op("xor", y, r);
            set(t_or, op("or", t_or, op("and", p, q)));
          }
        } else {
          const std::string d = op("wsub", x, y);
          r = op("wadd", d, k(1));
          if (check) {
            const std::string p = op("xor", x, y), q = op("xor", x, d);
            set(t_or, op("or", t_or, op("and", p, q)));
          }
        }
      }
      return memo[n] = r;
    };
    if (check) {
      for (std::size_t q = 0; q < l.reds.size(); ++q) {
        const VecNode::Kind rop = l.reds[q].op;
        std::string delta;
        if (red_raw[q]) {
          // every term is exact: the sum of the integers themselves, which the commit doubles
          auto iop = [&](const char *name, const std::string &x, const std::string &y) { return let("int", "(" + std::string(name) + " int " + x + " " + y + ")"); };
          for (auto t = l.reds[q].terms.rbegin(); t != l.reds[q].terms.rend(); ++t) {
            const std::string e = raw_as(t->second, true);
            if (rop == VecNode::kAdd) delta = delta.empty() ? (t->first ? iop("wsub", "(const int 0)", e) : e) : iop(t->first ? "wsub" : "wadd", delta, e);
            else delta = delta.empty() ? e : iop(rop == VecNode::kAnd ? "and" : rop == VecNode::kOr ? "or" : "xor", delta, e);
          }
          set(acc[q], iop(rop == VecNode::kAdd ? "wadd" : rop == VecNode::kAnd ? "and" : rop == VecNode::kOr ? "or" : "xor", acc[q], delta));
          continue;
        }
        for (auto t = l.reds[q].terms.rbegin(); t != l.reds[q].terms.rend(); ++t) {
          const std::string w = value(t->second);
          if (rop == VecNode::kAnd) {  // (the tag stays)
            delta = delta.empty() ? w : op("and", delta, w);
            continue;
          }
          const std::string e = op("wsub", w, k(1));  // (twice the term: the tag is the register's)
          if (rop != VecNode::kAdd) {
            delta = delta.empty() ? e : op(rop == VecNode::kOr ? "or" : "xor", delta, e);
            continue;
          }
          if (!exact(t->second) || bound[t->second] >= 1125899906842624.0L) {  // (2^50)
            const std::string up = op("wadd", w, k(1LL << (bits - 14)));
            set(t_rng, op("or", t_rng, up));
          }
          delta = delta.empty() ? (t->first ? op("wsub", k(0), e) : e) : op(t->first ? "wsub" : "wadd", delta, e);
        }
        set(acc[q], op(rop == VecNode::kAdd ? "wadd" : rop == VecNode::kAnd ? "and" : rop == VecNode::kOr ? "or" : "xor", acc[q], delta));
      }
    }
    if (check) {
      for (int n : l.sums) {
        if (!exact(n)) value(n);
      }
    }
    std::vector<std::string> vals;
    for (const auto &s : l.stores) vals.push_back(value(s.second));
    const std::string ret_val = l.ret >= 0 ? value(l.ret) : std::string();
    std::vector<std::string> bvals;
    for (const auto &s : l.bstores) {
      const bool ex = exact(s.second) || l.nodes[s.second].kind == VecNode::kConst;
      bvals.push_back(ex ? (check ? std::string() : raw_as(s.second, true)) : word_int(op("cshr", value(s.second), k(1))));
    }
    if (!check) {
      for (std::size_t q = 0; q < l.bstores.size(); ++q) {
        // (the low 8 bits of the integer, as mrbbc_str_setbyte keeps them)
        const std::string e = let(pt, "(offset " + at.at(l.bstores[q].first) + " " + (l.bstore_off[q] != 0 ? op("wadd", j, k(l.bstore_off[q])) : j) + ")");
        const std::string low = let("int", "(and int " + bvals[q] + " (const int 255))");
        c.line("(store unsigned_char " + e + " " + let("unsigned_char", "(iconv unsigned_char " + low + ")") + ")");
      }
      for (std::size_t q = 0; q < l.stores.size(); ++q) {
        const std::string e = let("(ptr " + wt + ")", "(offset " + at.at(l.stores[q].first) + " " + (l.store_off[q] != 0 ? op("wadd", off_of(), k(l.store_off[q] * g_value_bytes)) : off_of()) + ")");
        c.line("(store " + wt + " " + e + " " + vals[q] + ")");
      }
      if (l.ret >= 0) c.line("(store " + wt + " " + let("(ptr " + wt + ")", "(offset " + ret_at + " " + off_of() + ")") + " " + ret_val + ")");
    }
    set(j, op("wadd", j, k(1)));
    c.line("(goto " + top + ")))");
  };
  bool checks = !l.reds.empty();
  for (int n : l.sums) checks = checks || !exact(n);
  for (int n : l.ints) checks = checks || l.nodes[n].kind == VecNode::kElem;  // (an item stored as a byte)
  if (checks) {
    t_and = let(wt, k(-1));
    t_or = let(wt, k(0));
    t_rng = let(wt, k(0));
    t_mul = let(wt, k(0));
    for (std::size_t q = 0; q < l.reds.size(); ++q) {
      const int zero = l.reds[q].op == VecNode::kAnd ? -1 : 0;
      acc.push_back(red_raw[q] ? let("int", "(const int " + num(zero) + ")") : let(wt, k(zero)));
    }
    pass(true, "va");
    const std::string tag = op("and", t_and, k(1));
    c.line("(if " + cmp("eq", tag, k(1)) + " (then) (else (goto " + vx + ")))");
    c.line("(if " + cmp("ge.s", t_or, k(0)) + " (then) (else (goto " + vx + ")))");
    const std::string high = op("and", t_rng, k(-(1LL << (bits - 13))));
    c.line("(if " + cmp("eq", high, k(0)) + " (then) (else (goto " + vx + ")))");
    if (l.mul) {
      const std::string wide = op("and", t_mul, k(-(1LL << (bits / 2))));
      c.line("(if " + cmp("eq", wide, k(0)) + " (then) (else (goto " + vx + ")))");
    }
  }
  if (!l.stores.empty() || !l.bstores.empty() || l.ret >= 0) pass(false, "vb");
  // commit: the reductions, the counter
  for (std::size_t q = 0; q < l.reds.size(); ++q) {
    const VecNode::Kind rop = l.reds[q].op;
    std::string a2 = acc[q];
    if (red_raw[q]) {
      if (wt != "int") a2 = let(wt, "(iconv " + wt + " " + a2 + ")");
      a2 = op("wadd", a2, a2);
      if (rop == VecNode::kAnd) a2 = op("or", a2, k(1));  // (the tag stays)
    }
    const std::string w = op(rop == VecNode::kAdd ? "wadd" : rop == VecNode::kAnd ? "and" : rop == VecNode::kOr ? "or" : "xor", red_w[q], a2);
    c.line("(store " + wt + " " + let("(ptr " + wt + ")", "(offset " + reg_at(l.reds[q].reg) + " 0)") + " " + w + ")");
  }
  set(done, op("wadd", done, m));
  if (l.ret >= 0) c.line("(store " + wt + " " + ret_len + " " + op("wadd", first, done) + ")");
  const std::string iw = op("wadd", op("wmul", op("wadd", first, done), k(2)), k(1));
  c.line("(store " + wt + " " + let("(ptr " + wt + ")", "(offset " + (slot.empty() ? reg_at(l.ind) : slot_at(2)) + " 0)") + " " + iw + ")");
  c.line("(goto " + vc + ")");
  c.line("(label " + vx + ")");
}
