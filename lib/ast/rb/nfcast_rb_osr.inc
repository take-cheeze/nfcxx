// nfcast-rb's on-stack replacement (docs/notes/nfcast-rb.md), part of nfcast_rb.cpp (included there, after the Builder).
//
// A call that runs in the interpreter when its function's compiled code arrives moves to compiled code at its next loop
// back-edge, instead of staying interpreted until it returns. The compiled object has, for each function with a loop, an
// entry NAME__nfcast_osr(slots, regs, label) made from the function's IR here (osr_function) and compiled with the rest:
//   - its slots are the interpreter's: each `$"slot"` of the body becomes the address of that slot in the interpreter's
//     slot memory, which the entry gets as `slots` (the interpreter's layout: Builder::slot_off). That is what keeps the
//     call's GC frames valid: mrbbc_gc_enter linked the frame's address (`$"gcf"`, `$"frame"`) into the precise GC's chain
//     at the call's start, and the compiled continuation goes on with the same memory, to its mrbbc_gc_leave;
//   - its registers start with the interpreter's values. The entry is made from the function's IR as written, not as the
//     Builder rewrote it, so each register of the IR is one of:
//       - one the interpreter keeps in its register array (Builder::reg_map): declared at the entry, loaded from `regs`
//         at its dense number (8 bytes each), and each `let` of it in the body becomes a `set`;
//       - one it folded into a slot address (Builder::slot_reg) or a constant expression (Builder::const_reg): declared at
//         the entry as that address or expression, its `let` dropped;
//       - one local to a stretch of straight code (osr_locals; the registers the Builder substitutes into their one use
//         are among them, as it never moves an expression past a label): its `let` stays, and the entry needs no value;
//   - it then jumps to the loop header `label` (the Builder's number of it), and runs the rest of the call, returning its
//     result.
// The interpreter calls the entry from a Goto node, the backward goto of a loop, with its frame; the Goto's label is a
// label placed before the goto in the text, so the entry's headers (osr_headers) include it. The interpreter's frame stays
// on the C stack below the compiled one, so its slot memory lives as long as the compiled continuation. A raise is a
// longjmp, which crosses both, as it crosses any frames.

static const char kOsrSuffix[] = "__nfcast_osr";

// A loop back-edge in the interpreter: count it, let the tier's hook run (it may load the compiled object), and finish the
// call in compiled code when the function has an entry. True when the compiled continuation finished the call (f.ret is its
// result).
static bool osr_back_edge(Fn* fn, int label, Frame& f) {
  Module* m = fn->mod;
  ++m->stats.back_edges;
  if (!fn->osr && m->hook_every && ++m->hook_count >= m->hook_every) {
    m->hook_count = 0;
    m->hook(m, m->hook_data);
  }
  if (!fn->osr) return false;
  ++m->stats.osr_entries;
  const u64 a[3] = {reinterpret_cast<u64>(f.slots), reinterpret_cast<u64>(f.regs), static_cast<u64>(label)};
  f.ret = call_native(fn->osr, a, 3);
  return true;
}

static Sx osr_atom(std::string t) {
  Sx x;
  x.kind = Sx::Atom;
  x.text = std::move(t);
  return x;
}
static Sx osr_list(std::vector<Sx> kids) {
  Sx x;
  x.kind = Sx::List;
  x.kids = std::move(kids);
  return x;
}

static void osr_print(const Sx& x, std::string& o) {
  if (x.kind == Sx::List) {
    o += '(';
    for (std::size_t i = 0; i < x.kids.size(); ++i) {
      if (i) o += ' ';
      osr_print(x.kids[i], o);
    }
    o += ')';
    return;
  }
  if (x.kind == Sx::Atom) {
    o += x.text;
    return;
  }
  if (x.prefix) o += x.prefix;
  o += '"';
  for (unsigned char c : x.text) {
    if (c == '"' || c == '\\') {
      o += '\\';
      o += static_cast<char>(c);
    } else if (c < 32 || c >= 127) {
      char b[8];
      std::snprintf(b, sizeof b, "\\%03o", c);
      o += b;
    } else {
      o += static_cast<char>(c);
    }
  }
  o += '"';
}

// The loop headers of the statements X: the labels a goto after them, in the text, goes back to. Every Goto node is one of
// these (Builder::jump makes one for a label already placed); a few may have none (a goto the Builder dropped with a
// constant branch, or resolved through a label's alias), and the entry can start there all the same.
static void osr_headers(const Sx& x, const Builder& b, std::unordered_map<std::string, bool>& seen,
                        std::map<int, std::string>& headers) {
  if (x.kind != Sx::List) return;
  const std::string& h = x.head();
  if (h == "label" && x.kids.size() == 2) {
    seen[x.kids[1].text] = true;
    return;
  }
  if (h == "goto" && x.kids.size() == 2) {
    if (seen.count(x.kids[1].text)) headers[b.label_ids.at(x.kids[1].text)] = x.kids[1].text;
    return;
  }
  for (const Sx& k : x.kids) osr_headers(k, b, seen, headers);
}

// the registers of X: their largest number, the type each `let` gives one, and the number of times each appears
static void osr_regs(const Sx& x, unsigned& max, std::unordered_map<std::string, const Sx*>& types,
                     std::unordered_map<std::string, unsigned>& uses) {
  if (x.kind == Sx::Atom && x.text.size() > 1 && x.text[0] == '%') {
    max = std::max(max, static_cast<unsigned>(std::strtoul(x.text.c_str() + 1, nullptr, 10)));
    ++uses[x.text];
    return;
  }
  if (x.kind != Sx::List) return;
  if (x.head() == "let" && x.kids.size() == 4) types[x.kids[1].text] = &x.kids[2];
  for (const Sx& k : x.kids) osr_regs(k, max, types, uses);
}

// the times register R appears in X, counting on from N and stopping at WANT
static unsigned osr_count(const Sx& x, const std::string& r, unsigned n, unsigned want) {
  if (n >= want) return n;
  if (x.kind == Sx::Atom) return x.text == r ? n + 1 : n;
  if (x.kind != Sx::List) return n;
  for (const Sx& k : x.kids) n = osr_count(k, r, n, want);
  return n;
}

// The registers local to a stretch of straight code: each appears only after its `let`, in the rest of the block the let
// is in, before the next label of that block. An entry at a label never needs their values (it starts before the let,
// which runs before any use), so the entry does not load them and their lets stay. XS[FROM..] is a block.
static void osr_locals(const std::vector<Sx>& xs, std::size_t from,
                       const std::unordered_map<std::string, unsigned>& uses, std::unordered_map<std::string, bool>& local) {
  for (std::size_t i = from; i < xs.size(); ++i) {
    const Sx& x = xs[i];
    const std::string& h = x.head();
    if (h == "if") {
      for (std::size_t k = 2; k < x.kids.size(); ++k) osr_locals(x.kids[k].kids, 1, uses, local);
      continue;
    }
    if (h != "let" || x.kids.size() != 4) continue;
    const std::string& r = x.kids[1].text;
    unsigned want = uses.at(r) - 1, n = osr_count(x.kids[3], r, 0, want + 1);
    if (n) continue;  // the let reads the register itself
    for (std::size_t j = i + 1; j < xs.size() && n < want; ++j) {
      if (xs[j].head() == "label") break;
      n = osr_count(xs[j], r, n, want);
    }
    if (n == want) local[r] = true;
  }
}

struct OsrGen {
  std::unordered_map<std::string, std::string> slot_reg;  // a slot -> the register of its address
  std::unordered_map<std::string, bool> loaded;           // a register -> true when loaded at the entry (else folded)
  unsigned next = 0;

  Sx fresh() { return osr_atom("%" + std::to_string(next++)); }
  Sx expr(const Sx& x) {
    if (x.kind == Sx::Str && x.prefix == '$') return osr_atom(slot_reg.at(x.text));
    if (x.kind != Sx::List) return x;
    Sx y;
    y.kind = Sx::List;
    y.kids.reserve(x.kids.size());
    for (const Sx& k : x.kids) y.kids.push_back(expr(k));
    return y;
  }
  void block(const std::vector<Sx>& xs, std::size_t from, std::vector<Sx>& out) {
    for (std::size_t i = from; i < xs.size(); ++i) {
      const Sx& x = xs[i];
      const std::string& h = x.head();
      if (h == "slot") continue;
      // (FRAME_DEAD's statements: the slots here are the interpreter's, which reads them, so no store to one is dead)
      if (h == "own" || h == "dead") continue;
      if (h == "let" && x.kids.size() == 4) {
        auto it = loaded.find(x.kids[1].text);
        if (it != loaded.end() && !it->second) continue;  // folded: the entry declares it
        if (it != loaded.end()) {
          // declared at the entry: the let becomes a set (through a register of its own: a set takes an operand)
          Sx t = fresh();
          out.push_back(osr_list({x.kids[0], t, x.kids[2], expr(x.kids[3])}));
          out.push_back(osr_list({osr_atom("set"), x.kids[1], t}));
          continue;
        }
      }
      if (h == "if") {
        Sx y = osr_list({x.kids[0], expr(x.kids[1])});
        for (std::size_t k = 2; k < x.kids.size(); ++k) {
          Sx part = osr_list({x.kids[k].kids[0]});
          block(x.kids[k].kids, 1, part.kids);
          y.kids.push_back(std::move(part));
        }
        out.push_back(std::move(y));
        continue;
      }
      out.push_back(expr(x));
    }
  }
};

// the registers folded into constant expressions (Builder::const_reg) that X reads, each after those its expression reads
static void osr_consts(const Sx& x, const Builder& b, std::unordered_map<std::string, bool>& done,
                       std::vector<std::string>& order) {
  if (is_reg(x)) {
    auto it = b.const_reg.find(x.text);
    if (it == b.const_reg.end() || done.count(x.text)) return;
    done[x.text] = true;
    osr_consts(it->second, b, done, order);
    order.push_back(x.text);
    return;
  }
  for (const Sx& k : x.kids) osr_consts(k, b, done, order);
}

// Append to OUT the on-stack replacement entry of the function X, just built by B, when it has a loop.
static void osr_function(const Builder& b, const Sx& x, std::string& out) {
  std::size_t body_from = 2;
  const Sx* ret = nullptr;
  const Sx* params = nullptr;
  for (; body_from < x.kids.size(); ++body_from) {
    const std::string& h = x.kids[body_from].head();
    if (h == "ret") {
      ret = &x.kids[body_from];
    } else if (h == "params") {
      params = &x.kids[body_from];
    } else {
      break;
    }
  }
  if (!ret) return;
  std::unordered_map<std::string, bool> seen;
  std::map<int, std::string> headers;  // the interpreter's label number -> the label
  for (std::size_t i = body_from; i < x.kids.size(); ++i) osr_headers(x.kids[i], b, seen, headers);
  if (headers.empty()) return;
  unsigned max = 0;
  std::unordered_map<std::string, const Sx*> types;
  std::unordered_map<std::string, unsigned> uses;
  osr_regs(x, max, types, uses);
  std::unordered_map<std::string, bool> local;
  osr_locals(x.kids, body_from, uses, local);
  if (params)
    for (std::size_t k = 1; k < params->kids.size(); ++k) types[params->kids[k].kids[1].text] = &params->kids[k].kids.back();
  OsrGen g;
  g.next = max + 1;
  // the interpreter's registers in its order, then the folded ones
  std::vector<std::pair<unsigned, std::string>> regs;
  for (const auto& [num, dense] : b.reg_map) regs.emplace_back(dense, "%" + std::to_string(num));
  std::sort(regs.begin(), regs.end());
  std::vector<std::pair<unsigned, std::string>> live;  // the registers the entry loads
  for (const auto& [dense, name] : regs) {
    // a register with no type, or used before the let that folded it, has no entry state to take: no entry
    if (!types.count(name) || b.slot_reg.count(name)) return;
    if (local.count(name)) continue;
    g.loaded[name] = true;
    live.emplace_back(dense, name);
  }
  std::vector<std::pair<std::size_t, std::string>> folded;
  for (const auto& [name, off] : b.slot_reg) {
    if (!types.count(name)) return;
    folded.emplace_back(off, name);
    g.loaded[name] = false;
  }
  std::sort(folded.begin(), folded.end());
  std::unordered_map<std::string, bool> done;
  std::vector<std::string> consts;
  std::vector<std::string> const_names;
  for (const auto& [name, e] : b.const_reg) const_names.push_back(name);
  std::sort(const_names.begin(), const_names.end());
  for (const std::string& name : const_names) osr_consts(osr_atom(name), b, done, consts);
  for (const std::string& name : consts) {
    if (!types.count(name) || g.loaded.count(name)) return;
    g.loaded[name] = false;
  }
  Sx ps = g.fresh(), pr = g.fresh(), pl = g.fresh();
  std::string o = "(function ";
  Sx fname;
  fname.kind = Sx::Str;
  fname.text = x.kids[1].text + kOsrSuffix;
  osr_print(fname, o);
  o += ' ';
  osr_print(*ret, o);
  o += " (params (param " + ps.text + " \"osr_slots\" (ptr unsigned_char)) (param " + pr.text +
       " \"osr_regs\" (ptr long)) (param " + pl.text + " \"osr_label\" int))\n";
  auto line = [&o](const Sx& s) {
    o += "  ";
    osr_print(s, o);
    o += '\n';
  };
  auto num = [](std::size_t n) { return osr_atom(std::to_string(n)); };
  for (std::size_t i = body_from; i < x.kids.size(); ++i) {
    const Sx& s = x.kids[i];
    if (s.head() != "slot") continue;
    Sx r = g.fresh();
    g.slot_reg[s.kids[1].text] = r.text;
    line(osr_list({osr_atom("let"), r, osr_list({osr_atom("ptr"), s.kids[2]}),
                   osr_list({osr_atom("offset"), ps, num(b.slot_off.at(s.kids[1].text))})}));
  }
  for (const auto& [off, name] : folded)
    line(osr_list({osr_atom("let"), osr_atom(name), *types.at(name), osr_list({osr_atom("offset"), ps, num(off)})}));
  for (const std::string& name : consts)
    line(osr_list({osr_atom("let"), osr_atom(name), *types.at(name), g.expr(b.const_reg.at(name))}));
  for (const auto& [dense, name] : live) {
    const Sx& t = *types.at(name);
    line(osr_list({osr_atom("let"), osr_atom(name), t,
                   osr_list({osr_atom("load"), t, osr_list({osr_atom("offset"), pr, num(std::size_t{dense} * 8)})})}));
  }
  auto label = [](const std::string& l) {
    Sx s;
    s.kind = Sx::Str;
    s.text = l;
    return s;
  };
  for (auto it = headers.begin(); it != headers.end(); ++it) {
    Sx go = osr_list({osr_atom("goto"), label(it->second)});
    if (std::next(it) == headers.end()) {
      line(go);
    } else {
      Sx c = g.fresh();  // an if tests an operand
      line(osr_list({osr_atom("let"), c, osr_atom("bool"),
                     osr_list({osr_atom("eq"), osr_atom("int"), pl,
                               osr_list({osr_atom("const"), osr_atom("int"), num(static_cast<std::size_t>(it->first))})})}));
      line(osr_list({osr_atom("if"), c, osr_list({osr_atom("then"), go})}));
    }
  }
  std::vector<Sx> body;
  g.block(x.kids, body_from, body);
  for (const Sx& s : body) line(s);
  o += ")\n";
  out += o;
}
