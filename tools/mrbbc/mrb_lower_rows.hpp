// ROW_DISPATCH: `send(*TABLE[i])`, a computed send of a row of a constant table. Included by mrb_lower.cpp.
//
// The rows are PREDICTED, never trusted: the class bodies and the top level are run here over a small set of values (literal
// Arrays, Hashes, Symbols, Integers, Strings, `each` and the like, the program's own class methods), and a value this
// evaluator does not know stays unknown. The code at the send compares the row found at run time with the predicted one,
// element by element, and only then makes the direct call; any other row takes the send as it was. So the evaluator may be
// wrong or give up anywhere: that costs speed, not behaviour.

struct PV {
  enum K { Unk, Nil, True, False, Int, Sym, Str, Arr, Hsh, Mod, Blk };
  K k = Unk;
  long long i = 0;          // Int; Mod: the module's number
  std::string s;            // Sym, Str
  std::shared_ptr<std::vector<PV>> a;                  // Arr
  std::shared_ptr<std::vector<std::pair<PV, PV>>> h;   // Hsh
  const mrb::Irep *body = nullptr;                     // Blk: the block, its frame and self
  std::shared_ptr<struct PFrame> env;
  std::shared_ptr<PV> self;
  PV() = default;
  PV(K kind) : k(kind) {}
  static PV num(long long v) { PV r(Int); r.i = v; return r; }
  static PV name(K kind, const std::string &v) { PV r(kind); r.s = v; return r; }
  static PV array(std::vector<PV> v = {}) { PV r(Arr); r.a = std::make_shared<std::vector<PV>>(std::move(v)); return r; }
  bool truthy() const { return k != Nil && k != False; }
  bool operator==(const PV &o) const {
    if (k != o.k) return false;
    if (k == Int || k == Mod) return i == o.i;
    if (k == Sym || k == Str) return s == o.s;
    if (k == Arr) return a == o.a;  // (the same Array: a deep comparison of one that holds itself would not end)
    return k == Nil || k == True || k == False;
  }
};

struct PFrame {
  std::vector<PV> regs;
  std::shared_ptr<PFrame> up;  // the frame a block was made in
};

struct PModule {
  std::string path;
  int outer = -1;
  std::map<std::string, PV> consts;
  std::map<std::string, const mrb::Irep *> singletons;  // def self.name
};

class RowPredictor {
 public:
  explicit RowPredictor(const mrb::Irep &root) {
    mods_.push_back(PModule{});
    PV self(PV::Mod);
    run(root, self, {}, nullptr, 0);
  }
  // every constant of every module that holds an Array, with the module's path before its name
  std::vector<std::pair<std::string, PV>> tables() const {
    std::vector<std::pair<std::string, PV>> out;
    for (const PModule &m : mods_) {
      for (const auto &c : m.consts) {
        if (c.second.k == PV::Arr) out.emplace_back(m.path.empty() ? c.first : m.path + "::" + c.first, c.second);
      }
    }
    return out;
  }

 private:
  std::vector<PModule> mods_;
  long steps_ = 2000000;  // the instructions this evaluator runs at most (a loop it cannot end)
  static constexpr int kDepth = 16;
  static constexpr std::size_t kLen = 4096;
  static constexpr std::size_t kMade = 1024;  // the elements of an Array that `*` or `+` makes

  static int arg_count(const mrb::Irep &body, const std::vector<mrb::Insn> &insns) {
    (void)body;
    if (insns.empty() || insns[0].op != mrb::OP_ENTER) return 0;
    const std::uint32_t ax = insns[0].args.at(0);
    // (required parameters only: an optional, rest, post or keyword one leaves the body unrun)
    return (ax & 0x3ffffu) != 0 ? -1 : static_cast<int>((ax >> 18) & 0x1f);
  }

  PV lookup(int mod, const std::string &name) const {
    for (int m = mod; m >= 0; m = mods_[m].outer) {
      const auto it = mods_[m].consts.find(name);
      if (it != mods_[m].consts.end()) return it->second;
    }
    return PV();
  }

  int module_of(int outer, const std::string &name) {
    const auto it = mods_[outer].consts.find(name);
    if (it != mods_[outer].consts.end() && it->second.k == PV::Mod) return static_cast<int>(it->second.i);
    const int id = static_cast<int>(mods_.size());
    PModule m;
    m.path = mods_[outer].path.empty() ? name : mods_[outer].path + "::" + name;
    m.outer = outer;
    mods_.push_back(std::move(m));
    PV v(PV::Mod);
    v.i = id;
    mods_[outer].consts[name] = v;
    return id;
  }

  PV yield(const PV &blk, const std::vector<PV> &args, int depth) {
    --steps_;  // (a block this evaluator cannot run takes a step too, so a long loop of one ends)
    if (blk.k != PV::Blk) return PV();
    const std::vector<mrb::Insn> &insns = decode_lowered(*blk.body);
    const int req = arg_count(*blk.body, insns);
    if (req < 0) return PV();
    std::vector<PV> a = args;
    // (a block of two or more parameters given one Array takes its elements)
    if (req > 1 && a.size() == 1 && a[0].k == PV::Arr) a = std::vector<PV>(*args[0].a);
    a.resize(static_cast<std::size_t>(req));
    return run(*blk.body, *blk.self, a, blk.env, depth + 1);
  }

  PV call(const PV &recv, const std::string &name, const std::vector<PV> &args, const PV &blk, bool self_send, int depth) {
    if (depth >= kDepth) return PV();
    const std::size_t n = args.size();
    if (recv.k == PV::Mod) {
      const auto it = mods_[recv.i].singletons.find(name);
      if (it != mods_[recv.i].singletons.end()) {
        const std::vector<mrb::Insn> &insns = decode_lowered(*it->second);
        if (arg_count(*it->second, insns) != static_cast<int>(n)) return PV();
        return run(*it->second, recv, args, nullptr, depth + 1);
      }
      (void)self_send;
      return PV();
    }
    if (name == "!" && n == 0 && recv.k != PV::Unk) return PV(recv.truthy() ? PV::False : PV::True);
    if ((name == "==" || name == "!=") && n == 1 && recv.k != PV::Unk && args[0].k != PV::Unk)
      return PV((recv == args[0]) == (name == "==") ? PV::True : PV::False);
    if (name == "nil?" && n == 0 && recv.k != PV::Unk) return PV(recv.k == PV::Nil ? PV::True : PV::False);
    if ((name == "is_a?" || name == "kind_of?") && n == 1 && recv.k != PV::Unk && args[0].k == PV::Str) {
      const std::string &c = args[0].s;  // (a core class's name: GETCONST of one gives it)
      const bool is = (c == "Array" && recv.k == PV::Arr) || (c == "Hash" && recv.k == PV::Hsh) || (c == "Symbol" && recv.k == PV::Sym) ||
                      (c == "String" && recv.k == PV::Str) || (c == "Integer" && recv.k == PV::Int);
      return PV(is ? PV::True : PV::False);
    }
    switch (recv.k) {
      case PV::Int: {
        if (n == 1 && args[0].k == PV::Int) {
          const long long x = recv.i, y = args[0].i;
          if (name == "&") return PV::num(x & y);
          if (name == "|") return PV::num(x | y);
          if (name == "^") return PV::num(x ^ y);
          if (name == ">>" && y >= 0 && y < 63) return PV::num(x >> y);
          if (name == "<<" && y >= 0 && y < 32 && x >= 0 && x < (1ll << 30)) return PV::num(x << y);
          if (name == "%" && y > 0 && x >= 0) return PV::num(x % y);
        }
        if (name == "[]" && n == 1 && args[0].k == PV::Int && args[0].i >= 0 && args[0].i < 63) return PV::num((recv.i >> args[0].i) & 1);
        if (name == "times" && n == 0 && blk.k == PV::Blk) {
          for (long long j = 0; j < recv.i && steps_ > 0; ++j) yield(blk, {PV::num(j)}, depth);
          return recv;
        }
        return PV();
      }
      case PV::Sym:
      case PV::Str: {
        if (name == "to_s" && n == 0) return PV::name(PV::Str, recv.s);
        if (name == "to_sym" && n == 0) return PV::name(PV::Sym, recv.s);
        if (name == "start_with?" && n == 1 && args[0].k == PV::Str) return PV(recv.s.rfind(args[0].s, 0) == 0 ? PV::True : PV::False);
        if (name == "end_with?" && n == 1 && args[0].k == PV::Str)
          return PV(recv.s.size() >= args[0].s.size() && recv.s.compare(recv.s.size() - args[0].s.size(), args[0].s.size(), args[0].s) == 0 ? PV::True : PV::False);
        return PV();
      }
      case PV::Arr: {
        std::vector<PV> &v = *recv.a;
        if (name == "freeze" && n == 0) return recv;
        if (name == "size" && n == 0) return PV::num(static_cast<long long>(v.size()));
        if (name == "include?" && n == 1 && args[0].k != PV::Unk) {
          for (const PV &e : v) {
            if (e == args[0]) return PV(PV::True);
            if (e.k == PV::Unk) return PV();
          }
          return PV(PV::False);
        }
        if (name == "[]" && n == 1 && args[0].k == PV::Int) return index(recv, args[0]);
        if (name == "[]=" && n == 2) {
          store(recv, args[0], args[1]);
          return args[1];
        }
        if ((name == "<<" || name == "push") && v.size() + n <= kLen) {
          v.insert(v.end(), args.begin(), args.end());
          return recv;
        }
        if (name == "*" && n == 1 && args[0].k == PV::Int && args[0].i >= 0 && args[0].i <= static_cast<long long>(kMade) &&
            static_cast<std::size_t>(args[0].i) * v.size() <= kMade) {
          std::vector<PV> out;
          for (long long j = 0; j < args[0].i; ++j) out.insert(out.end(), v.begin(), v.end());
          return PV::array(std::move(out));
        }
        if (name == "+" && n == 1 && args[0].k == PV::Arr && v.size() + args[0].a->size() <= kMade) {
          std::vector<PV> out = v;
          out.insert(out.end(), args[0].a->begin(), args[0].a->end());
          return PV::array(std::move(out));
        }
        if (blk.k == PV::Blk && n == 0 && (name == "each" || name == "map" || name == "each_with_index")) {
          std::vector<PV> out;
          for (std::size_t j = 0; j < v.size() && j < kLen && steps_ > 0; ++j) {
            std::vector<PV> y{v[j]};
            if (name == "each_with_index") y.push_back(PV::num(static_cast<long long>(j)));
            out.push_back(yield(blk, y, depth));
          }
          return name == "map" ? PV::array(std::move(out)) : recv;
        }
        return PV();
      }
      case PV::Hsh: {
        if (name == "freeze" && n == 0) return recv;
        if (name == "[]" && n == 1) return index(recv, args[0]);
        if (name == "[]=" && n == 2) {
          store(recv, args[0], args[1]);
          return args[1];
        }
        if (name == "each" && n == 0 && blk.k == PV::Blk) {
          for (std::size_t j = 0; j < recv.h->size() && steps_ > 0; ++j) yield(blk, {(*recv.h)[j].first, (*recv.h)[j].second}, depth);
          return recv;
        }
        return PV();
      }
      default: return PV();
    }
  }

  static PV index(const PV &recv, const PV &at) {
    if (recv.k == PV::Arr && at.k == PV::Int) {
      long long i = at.i < 0 ? at.i + static_cast<long long>(recv.a->size()) : at.i;
      if (i < 0 || static_cast<std::size_t>(i) >= recv.a->size()) return PV(PV::Nil);
      return (*recv.a)[static_cast<std::size_t>(i)];
    }
    if (recv.k == PV::Hsh && at.k != PV::Unk) {
      for (const auto &e : *recv.h) {
        if (e.first == at) return e.second;
      }
      return PV(PV::Nil);
    }
    return PV();
  }

  static void store(const PV &recv, const PV &at, const PV &v) {
    if (recv.k == PV::Arr && at.k == PV::Int && at.i >= 0 && static_cast<std::size_t>(at.i) < kLen) {
      if (static_cast<std::size_t>(at.i) >= recv.a->size()) recv.a->resize(static_cast<std::size_t>(at.i) + 1, PV(PV::Nil));
      (*recv.a)[static_cast<std::size_t>(at.i)] = v;
    } else if (recv.k == PV::Hsh && at.k != PV::Unk && recv.h->size() < kLen) {
      for (auto &e : *recv.h) {
        if (e.first == at) {
          e.second = v;
          return;
        }
      }
      recv.h->emplace_back(at, v);
    }
  }

  // The body's value. A body with a catch table, or past the budget, is left at that point.
  PV run(const mrb::Irep &irep, const PV &self, const std::vector<PV> &args, std::shared_ptr<PFrame> up, int depth) {
    if (depth >= kDepth) return PV();
    const std::vector<mrb::Insn> &insns = decode_lowered(irep);
    std::shared_ptr<PFrame> frame = std::make_shared<PFrame>();
    frame->up = std::move(up);
    std::vector<PV> &r = frame->regs;
    r.resize(static_cast<std::size_t>(irep.nregs) + 16);
    r[0] = self;
    for (std::size_t j = 0; j < args.size() && j + 1 < r.size(); ++j) r[j + 1] = args[j];
    std::unordered_map<std::size_t, std::size_t> at;
    for (std::size_t j = 0; j < insns.size(); ++j) at[insns[j].pc] = j;
    for (std::size_t pc = 0; pc < insns.size() && steps_ > 0; ++pc) {
      --steps_;
      const mrb::Insn &in = insns[pc];
      const auto &x = in.args;
      const auto reg = [&](std::size_t k) -> PV & {
        static PV spare;
        if (k < r.size()) return r[k];
        spare = PV();
        return spare;
      };
      const auto jump = [&](long long off) {
        const auto it = at.find(jump_target(in, off));
        if (it == at.end()) return false;
        pc = it->second - 1;
        return true;
      };
      const auto upvar = [&](std::uint32_t slot, std::uint32_t level) -> PV * {
        PFrame *f = frame->up.get();
        for (std::uint32_t l = 0; l < level && f != nullptr; ++l) f = f->up.get();
        return f != nullptr && slot < f->regs.size() ? &f->regs[slot] : nullptr;
      };
      switch (in.op) {
        case mrb::OP_NOP:
        case mrb::OP_ENTER:
        case mrb::OP_KEYEND:
          break;
        case mrb::OP_MOVE: reg(x[0]) = reg(x[1]); break;
        case mrb::OP_LOADI8: reg(x[0]) = PV::num(x[1]); break;
        case mrb::OP_LOADINEG: reg(x[0]) = PV::num(-static_cast<long long>(x[1])); break;
        case mrb::OP_LOADI__1: reg(x[0]) = PV::num(-1); break;
        case mrb::OP_LOADI_0: case mrb::OP_LOADI_1: case mrb::OP_LOADI_2: case mrb::OP_LOADI_3:
        case mrb::OP_LOADI_4: case mrb::OP_LOADI_5: case mrb::OP_LOADI_6: case mrb::OP_LOADI_7:
          reg(x[0]) = PV::num(in.op - mrb::OP_LOADI_0);
          break;
        case mrb::OP_LOADI16: reg(x[0]) = PV::num(s16(x[1])); break;
        case mrb::OP_LOADI32:
          reg(x[0]) = PV::num(static_cast<std::int32_t>((static_cast<std::uint32_t>(x[1]) << 16) | static_cast<std::uint32_t>(x[2])));
          break;
        case mrb::OP_LOADL:
          reg(x[0]) = x[1] < irep.pool.size() && irep.pool[x[1]].kind == mrb::Pool::Kind::Int ? PV::num(irep.pool[x[1]].i) : PV();
          break;
        case mrb::OP_LOADSYM: reg(x[0]) = x[1] < irep.syms.size() ? PV::name(PV::Sym, irep.syms[x[1]]) : PV(); break;
        case mrb::OP_SYMBOL: case mrb::OP_STRING:
          reg(x[0]) = x[1] < irep.pool.size() && irep.pool[x[1]].kind == mrb::Pool::Kind::Str
                          ? PV::name(in.op == mrb::OP_SYMBOL ? PV::Sym : PV::Str, irep.pool[x[1]].s)
                          : PV();
          break;
        case mrb::OP_LOADNIL: reg(x[0]) = PV(PV::Nil); break;
        case mrb::OP_LOADTRUE: reg(x[0]) = PV(PV::True); break;
        case mrb::OP_LOADFALSE: reg(x[0]) = PV(PV::False); break;
        case mrb::OP_LOADSELF: reg(x[0]) = self; break;
        case mrb::OP_ARRAY: case mrb::OP_ARRAY2: {
          const std::uint32_t src = in.op == mrb::OP_ARRAY ? x[0] : x[1], n = in.op == mrb::OP_ARRAY ? x[1] : x[2];
          std::vector<PV> v;
          for (std::uint32_t j = 0; j < n; ++j) v.push_back(reg(src + j));
          reg(x[0]) = PV::array(std::move(v));
          break;
        }
        case mrb::OP_ARYPUSH:
          if (reg(x[0]).k == PV::Arr && reg(x[0]).a->size() + x[1] <= kLen) {
            for (std::uint32_t j = 1; j <= x[1]; ++j) reg(x[0]).a->push_back(reg(x[0] + j));
          } else {
            reg(x[0]) = PV();
          }
          break;
        case mrb::OP_ARYCAT: {
          PV &to = reg(x[0]);
          PV from = reg(x[0] + 1);
          // (a splat of a value with no to_a: itself; of nil: nothing)
          if (from.k == PV::Nil) from = PV::array();
          else if (from.k == PV::Sym || from.k == PV::Int || from.k == PV::Str) from = PV::array({from});
          if (from.k != PV::Arr || (to.k != PV::Nil && to.k != PV::Arr)) {
            to = PV();
          } else if (to.k == PV::Nil) {
            to = PV::array(*from.a);
          } else if (to.a->size() + from.a->size() <= kLen) {
            const std::vector<PV> add = *from.a;
            to.a->insert(to.a->end(), add.begin(), add.end());
          }
          break;
        }
        case mrb::OP_AREF: {
          const PV from = reg(x[1]);
          reg(x[0]) = from.k == PV::Arr ? index(from, PV::num(x[2])) : from.k == PV::Unk ? PV() : x[2] == 0 ? from : PV(PV::Nil);
          break;
        }
        case mrb::OP_HASH: case mrb::OP_HASHADD: {
          PV h(PV::Hsh);
          h.h = std::make_shared<std::vector<std::pair<PV, PV>>>();
          std::uint32_t first = x[0];
          if (in.op == mrb::OP_HASHADD) {
            h = reg(x[0]);
            first = x[0] + 1;
          }
          if (h.k == PV::Hsh) {
            for (std::uint32_t j = 0; j < x[1]; ++j) store(h, reg(first + 2 * j), reg(first + 2 * j + 1));
          }
          reg(x[0]) = h;
          break;
        }
        case mrb::OP_GETIDX: reg(x[0]) = index(reg(x[0]), reg(x[0] + 1)); break;
        case mrb::OP_GETIDX0: reg(x[0]) = index(reg(x[1]), PV::num(0)); break;
        case mrb::OP_SETIDX: store(reg(x[0]), reg(x[0] + 1), reg(x[0] + 2)); break;
        case mrb::OP_GETCONST: {
          const std::string &name = sym_at(irep, x[1], in.pc);
          PV v = lookup(self.k == PV::Mod ? static_cast<int>(self.i) : 0, name);
          if (v.k == PV::Unk && (name == "Array" || name == "Hash" || name == "Symbol" || name == "String" || name == "Integer"))
            v = PV::name(PV::Str, name);
          reg(x[0]) = v;
          break;
        }
        case mrb::OP_GETMCNST: {
          const PV outer = reg(x[0]);
          const auto &name = sym_at(irep, x[1], in.pc);
          PV v;
          if (outer.k == PV::Mod) {
            const auto it = mods_[outer.i].consts.find(name);
            if (it != mods_[outer.i].consts.end()) v = it->second;
          }
          reg(x[0]) = v;
          break;
        }
        case mrb::OP_SETCONST:
          if (self.k == PV::Mod) mods_[self.i].consts[sym_at(irep, x[1], in.pc)] = reg(x[0]);
          else mods_[0].consts[sym_at(irep, x[1], in.pc)] = reg(x[0]);
          break;
        case mrb::OP_SETMCNST:
          if (reg(x[0] + 1).k == PV::Mod) mods_[reg(x[0] + 1).i].consts[sym_at(irep, x[1], in.pc)] = reg(x[0]);
          break;
        case mrb::OP_GETUPVAR: {
          const PV *v = upvar(x[1], x[2]);
          reg(x[0]) = v != nullptr ? *v : PV();
          break;
        }
        case mrb::OP_SETUPVAR:
          if (PV *v = upvar(x[1], x[2]); v != nullptr) *v = reg(x[0]);
          break;
        case mrb::OP_BLOCK: {
          PV b(PV::Blk);
          if (x[1] < irep.reps.size()) {
            b.body = &irep.reps[x[1]];
            b.env = frame;
            b.self = std::make_shared<PV>(self);
          } else {
            b = PV();
          }
          reg(x[0]) = b;
          break;
        }
        case mrb::OP_OCLASS: reg(x[0]) = PV(PV::Mod); break;  // (Object)
        case mrb::OP_CLASS: case mrb::OP_MODULE: {
          const PV outer = reg(x[0]);
          const int from = outer.k == PV::Mod ? static_cast<int>(outer.i) : self.k == PV::Mod ? static_cast<int>(self.i) : 0;
          PV m(PV::Mod);
          m.i = module_of(from, sym_at(irep, x[1], in.pc));
          reg(x[0]) = m;
          break;
        }
        case mrb::OP_EXEC:
          if (reg(x[0]).k == PV::Mod && x[1] < irep.reps.size()) run(irep.reps[x[1]], PV(reg(x[0])), {}, nullptr, depth + 1);
          reg(x[0]) = PV();
          break;
        case mrb::OP_SDEF:
          if (reg(x[0]).k == PV::Mod && x[2] < irep.reps.size()) mods_[reg(x[0]).i].singletons[sym_at(irep, x[1], in.pc)] = &irep.reps[x[2]];
          reg(x[0]) = PV::name(PV::Sym, sym_at(irep, x[1], in.pc));
          break;
        case mrb::OP_TDEF: reg(x[0]) = PV::name(PV::Sym, sym_at(irep, x[1], in.pc)); break;
        case mrb::OP_SEND: case mrb::OP_SEND0: case mrb::OP_SENDB: case mrb::OP_SSEND: case mrb::OP_SSEND0: case mrb::OP_SSENDB: {
          const bool self_send = in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0 || in.op == mrb::OP_SSENDB;
          const bool has_blk = in.op == mrb::OP_SENDB || in.op == mrb::OP_SSENDB;
          const unsigned n = in.op == mrb::OP_SEND0 || in.op == mrb::OP_SSEND0 ? 0 : x[2] & 0x0f;
          const unsigned k = in.op == mrb::OP_SEND0 || in.op == mrb::OP_SSEND0 ? 0 : x[2] >> 4;
          const std::uint32_t a = x[0];
          PV result;
          if (k == 0) {
            std::vector<PV> call_args;
            bool ok = true;
            if (n == 15) {
              ok = reg(a + 1).k == PV::Arr;
              if (ok) call_args = *reg(a + 1).a;
            } else {
              for (unsigned j = 1; j <= n; ++j) call_args.push_back(reg(a + j));
            }
            const PV blk = has_blk ? reg(a + (n == 15 ? 2 : n + 1)) : PV();
            if (ok) result = call(self_send ? self : PV(reg(a)), sym_at(irep, x[1], in.pc), call_args, blk, self_send, depth);
          }
          reg(a) = result;
          break;
        }
        case mrb::OP_ADD: case mrb::OP_SUB: case mrb::OP_MUL: {
          const PV l = reg(x[0]), rr = reg(x[0] + 1);
          const bool ints = l.k == PV::Int && rr.k == PV::Int && std::llabs(l.i) < (1ll << 30) && std::llabs(rr.i) < (1ll << 30);
          reg(x[0]) = ints ? PV::num(in.op == mrb::OP_ADD ? l.i + rr.i : in.op == mrb::OP_SUB ? l.i - rr.i : l.i * rr.i) : PV();
          break;
        }
        case mrb::OP_ADDI: case mrb::OP_SUBI: {
          const PV l = reg(x[0]);
          reg(x[0]) = l.k == PV::Int && std::llabs(l.i) < (1ll << 30)
                          ? PV::num(in.op == mrb::OP_ADDI ? l.i + x[1] : l.i - x[1])
                          : PV();
          break;
        }
        case mrb::OP_EQ: case mrb::OP_LT: case mrb::OP_LE: case mrb::OP_GT: case mrb::OP_GE: {
          const PV l = reg(x[0]), rr = reg(x[0] + 1);
          PV v;
          if (in.op == mrb::OP_EQ && l.k != PV::Unk && rr.k != PV::Unk) v = PV(l == rr ? PV::True : PV::False);
          else if (l.k == PV::Int && rr.k == PV::Int)
            v = PV((in.op == mrb::OP_LT ? l.i < rr.i : in.op == mrb::OP_LE ? l.i <= rr.i : in.op == mrb::OP_GT ? l.i > rr.i : l.i >= rr.i) ? PV::True : PV::False);
          reg(x[0]) = v;
          break;
        }
        // (an unknown condition goes on with the next instruction)
        case mrb::OP_JMP:
          if (!jump(s16(x[0]))) return PV();
          break;
        case mrb::OP_JMPIF:
          if (reg(x[0]).k != PV::Unk && reg(x[0]).truthy() && !jump(s16(x[1]))) return PV();
          break;
        case mrb::OP_JMPNOT:
          if (reg(x[0]).k != PV::Unk && !reg(x[0]).truthy() && !jump(s16(x[1]))) return PV();
          break;
        case mrb::OP_JMPNIL:
          if (reg(x[0]).k == PV::Nil && !jump(s16(x[1]))) return PV();
          break;
        case mrb::OP_RETURN: case mrb::OP_RETURN_BLK: case mrb::OP_BREAK: return reg(x[0]);
        case mrb::OP_RETSELF: return self;
        case mrb::OP_RETNIL: return PV(PV::Nil);
        case mrb::OP_RETTRUE: return PV(PV::True);
        case mrb::OP_RETFALSE: return PV(PV::False);
        case mrb::OP_STOP: return PV();
        default:
          // (an instruction it does not run: its first operand is the register it writes, if any)
          if (!x.empty()) reg(x[0]) = PV();
          break;
      }
    }
    return PV();
  }
};

// ROW_ENTRY: whether the body sends a parameter as a name (`send(p, ...)`) whose predicted Symbol syms has; the parameter's
// index, or -1. The send at insns[i] whose name register a MOVE from a parameter filled.
int row_param_send(const std::vector<mrb::Insn> &insns, const mrb::Irep &irep, std::size_t i) {
  const mrb::Insn &in = insns[i];
  if (in.op != mrb::OP_SSEND && in.op != mrb::OP_SEND) return -1;
  const unsigned a = in.args.at(0), n = in.args.at(2) & 0x0f;
  if (n == 0 || n == 15 || in.args.at(2) >> 4 != 0) return -1;
  const std::string &name = sym_at(irep, in.args.at(1), in.pc);
  if (name != "send" && name != "__send__") return -1;
  for (std::size_t j = i; j-- > 0 && j + 8 > i;) {
    const mrb::Insn &p = insns[j];
    if (p.args.empty() || p.args.at(0) != a + 1) continue;
    return p.op == mrb::OP_MOVE && p.args.at(1) > 0 ? static_cast<int>(p.args.at(1)) - 1 : -1;
  }
  return -1;
}

// Whether parameter register r keeps the caller's value through the whole body, so that a row's entry (called only with the
// verified Symbol in it) may send it with no test: no instruction names r as its first operand, no block is made (it could
// assign it), no rescue (whose RESCUE writes its second operand), no APOST (it writes the registers after its first).
// (Conservative: any other write has r first.)
bool row_param_kept(const std::vector<mrb::Insn> &insns, const mrb::Irep &irep, unsigned r) {
  if (!irep.reps.empty() || !irep.catches.empty()) return false;
  for (const mrb::Insn &in : insns) {
    if (in.op == mrb::OP_ENTER) continue;
    if (in.op == mrb::OP_APOST || (!in.args.empty() && in.args.at(0) == r)) return false;
  }
  return true;
}
