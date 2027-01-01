// STRUCT_FLOW (docs/notes/mrbbc-pathb.md, "Struct members"): the instances of a `Name = Struct.new(:a, :b)` class in type flow.
// Each such class is one site of ARRAY_ELEMS, so the values are followed, and given up (arrs_lose), by the same rules as the
// Arrays of a literal: an instance in a register of no known kind is therefore never one of a class that still has member
// kinds, and a store through such a register changes nothing the flow claims. A class whose instances escape keeps no member
// kind. The lowering outside type_facts_raw sees no struct kind (arrs_plain). Included by mrb_lower.cpp.

struct StructClass {
  std::string full;                  // the constant's full name
  std::vector<std::string> members;
  std::set<std::string> methods;     // the block's or class body's own defs (all read-only on self, struct_body_safe)
  std::vector<int> kinds;            // per member: the join of everything stored in it
  int site = -1;                     // its site in g_arrs, once one of its `new` calls was reached
  const char *off = nullptr;         // why it is not followed
};
struct StructFlow {
  std::vector<StructClass> classes;
  std::map<std::pair<const mrb::Irep *, std::size_t>, int> new_sites;  // a `new` send of a followed class's constant -> the class
  std::set<std::pair<const mrb::Irep *, std::size_t>> typed_blocks;    // SENDB of an Array whose block parameter got the element
  std::set<std::string> nil_free;  // the member names nil has no method of: a send of one to nil raises
};
StructFlow g_sflow;
bool g_struct_flow = true;  // LowerOptions::struct_flow

// The struct class of a kind, or -1
int struct_of(int k) {
  const int c = arrs_class(k);
  return c >= 0 ? g_arrs.st[static_cast<std::size_t>(c)] : -1;
}
// The kind of what class i's `new` gives (kTyNone: not followed)
int struct_kind(int i) {
  StructClass &sc = g_sflow.classes[static_cast<std::size_t>(i)];
  if (sc.site < 0) {
    if (!g_arrs.on || g_arrs.frozen) return kTyNone;
    sc.site = static_cast<int>(g_arrs.parent.size());
    g_arrs.parent.push_back(sc.site);
    g_arrs.elem.push_back(kTyNone);  // (no element: every Array rule reads nothing from it)
    g_arrs.hash.push_back(false);
    g_arrs.inner.emplace_back();
    g_arrs.shown.push_back(false);
    g_arrs.escaped.push_back(false);
    g_arrs.st.push_back(i);
  }
  return kTyArrS + sc.site;
}
// The kind a read of member m gives (kTyNone: anything)
int struct_member_kind(int i, std::size_t m) {
  const StructClass &sc = g_sflow.classes[static_cast<std::size_t>(i)];
  if (sc.site < 0) return kTyBot;
  return g_arrs.escaped[static_cast<std::size_t>(sc.site)] ? static_cast<int>(kTyNone) : sc.kinds[m];
}
// A value of kind v is stored in member m of class i
void struct_store(int i, std::size_t m, int v) {
  if (g_arrs.frozen) return;
  StructClass &sc = g_sflow.classes[static_cast<std::size_t>(i)];
  // (a method of the class may hand a member's value to its caller, or write into it: such a class holds no site's value)
  if (arrs_class(v) >= 0 && (!sc.methods.empty() || (sc.site >= 0 && g_arrs.escaped[static_cast<std::size_t>(sc.site)]))) {
    arrs_lose(v);
    v = ty_has_nil(v) ? ty_maybe(arrs_plain(v)) : arrs_plain(v);
  }
  const int was = sc.kinds[m];
  const int j = ty_join(was, v);
  // (a join that drops a site's value loses it, also where ty_join is asked quietly)
  if (arrs_class(was) >= 0 && arrs_class(j) != arrs_class(was)) arrs_lose(was);
  if (arrs_class(v) >= 0 && arrs_class(j) != arrs_class(v)) arrs_lose(v);
  if (j == was) return;
  sc.kinds[m] = j;
  ++g_arrs.changed;
}
// Class i's instances are no longer all in the flow's view (arrs_lose): what its members held is not either
void struct_lose_members(int i) {
  StructClass &sc = g_sflow.classes[static_cast<std::size_t>(i)];
  for (std::size_t m = 0; m < sc.kinds.size(); ++m) {
    const int k = sc.kinds[m];
    sc.kinds[m] = kTyNone;
    if (arrs_class(k) >= 0) arrs_lose(k);
  }
}
// The values of a struct's members leave it (to_a, each, a computed index): what they hold is no longer followed
void struct_spill_members(int i) {
  for (const int k : g_sflow.classes[static_cast<std::size_t>(i)].kinds) {
    if (arrs_class(k) >= 0) arrs_lose(k);
  }
}
// Whether the elements of the site of Array kind k are structs
bool struct_elems(int k) {
  const int c = arrs_class(k);
  return c >= 0 && struct_of(g_arrs.elem[static_cast<std::size_t>(c)]) >= 0;
}
// The elements of k leave its Array in a way the flow does not follow (a copy, a block with no typed parameter)
void struct_spill_elems(int k) {
  if (struct_elems(k)) arrs_lose(g_arrs.elem[static_cast<std::size_t>(arrs_class(k))]);
}
// Whether a followed class has a member of the name
bool struct_member_name(const std::string &name) {
  return std::any_of(g_sflow.classes.begin(), g_sflow.classes.end(), [&](const StructClass &sc) {
    return sc.off == nullptr && std::find(sc.members.begin(), sc.members.end(), name) != sc.members.end();
  });
}

// The index of `s[key]` when register r holds a literal loaded in the straight line before instruction i (-1: not known)
int struct_key(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i, std::uint32_t r, const StructClass &sc) {
  const std::set<std::size_t> landing = landing_pcs(irep, insns);
  for (std::size_t j = i; j-- > 0;) {
    const mrb::Insn &w = insns[j];
    if (landing.count(insns[j + 1].pc) != 0 || is_jump_op(w.op)) return -1;
    if (w.args.empty() || w.args[0] != r) continue;
    if (w.op == mrb::OP_LOADSYM) {
      const auto at = std::find(sc.members.begin(), sc.members.end(), sym_at(irep, w.args.at(1), w.pc));
      return at == sc.members.end() ? -1 : static_cast<int>(at - sc.members.begin());
    }
    long v = -1;
    if (w.op >= mrb::OP_LOADI_0 && w.op <= mrb::OP_LOADI_7) v = w.op - mrb::OP_LOADI_0;
    else if (w.op == mrb::OP_LOADI8) v = static_cast<long>(w.args.at(1));
    return v >= 0 && v < static_cast<long>(sc.members.size()) ? static_cast<int>(v) : -1;
  }
  return -1;
}

// What a send to an instance of a followed class does, for type_facts_raw and type_flow_prepare alike
//   kStRead    gives member `member` (-1: one of them, not known which)
//   kStWrite   stores register `value` in member `member` (-1: in any of them), and gives it
//   kStSelf    gives the instance, or a copy of it (dup, clone)
//   kStPure    gives none of the members' values
//   kStValues  gives members' values to code the flow does not follow (to_a, each)
//   kStOther   anything else: the instance is out of view
enum StructUse { kStRead, kStWrite, kStSelf, kStPure, kStValues, kStOther };
struct StructSend {
  StructUse use = kStOther;
  int member = -1;
  std::uint32_t value = 0;
  bool handled = false;
  bool own = false;  // a method of the class's own, which only reads: the instance stays in view
};
StructSend struct_send(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i, int recv_k) {
  static const std::set<std::string> kernel = {"is_a?", "kind_of?", "instance_of?", "nil?", "frozen?", "respond_to?", "class",
                                               "object_id", "!", "!=", "equal?"};
  static const std::set<std::string> values = {"to_a", "values", "to_h", "each", "each_pair", "inspect", "to_s", "hash",
                                               "values_at", "select", "deconstruct"};
  const mrb::Insn &in = insns[i];
  const StructClass &sc = g_sflow.classes[static_cast<std::size_t>(struct_of(recv_k))];
  const std::uint32_t a = in.args.at(0);
  const bool idx = in.op == mrb::OP_GETIDX || in.op == mrb::OP_GETIDX0, set = in.op == mrb::OP_SETIDX;
  const std::string name = idx ? "[]" : set ? "[]=" : sym_at(irep, in.args.at(1), in.pc);
  const unsigned c = idx ? 1 : set ? 2 : in.op == mrb::OP_SEND0 ? 0 : in.args.at(2);
  const unsigned n = c & 0x0f, k = (c >> 4) & 0x0f;
  const bool blk = in.op == mrb::OP_SENDB;
  StructSend out;
  auto member_of = [&](const std::string &m) {
    const auto at = std::find(sc.members.begin(), sc.members.end(), m);
    return at == sc.members.end() ? -1 : static_cast<int>(at - sc.members.begin());
  };
  if (k != 0 || n == 15) {
    out.use = kStOther;
  } else if (n == 0 && !blk && member_of(name) >= 0) {
    out.use = kStRead;
    out.member = member_of(name);
  } else if (n == 1 && !blk && !name.empty() && name.back() == '=' && member_of(name.substr(0, name.size() - 1)) >= 0) {
    out.use = kStWrite;
    out.member = member_of(name.substr(0, name.size() - 1));
    out.value = a + 1;
  } else if (n == 1 && !blk && name == "[]") {
    out.use = kStRead;
    out.member = in.op == mrb::OP_GETIDX0 ? 0 : struct_key(irep, insns, i, a + 1, sc);
  } else if (n == 2 && !blk && name == "[]=") {
    out.use = kStWrite;
    out.member = struct_key(irep, insns, i, a + 1, sc);
    out.value = a + 2;
  } else if (n == 0 && !blk && (name == "dup" || name == "clone" || name == "freeze" || name == "itself")) {
    out.use = kStSelf;
  } else if (name == "size" || name == "length" || name == "members" ? true
             : (kernel.count(name) != 0 || name == "==") && sh.defined.count(name) == 0) {
    out.use = kStPure;
  } else if (values.count(name) != 0 || name == "==") {  // (a `==` of the program's may be given a member's value)
    out.use = kStValues;
  }
  out.handled = out.use != kStOther;
  out.own = !out.handled && sc.methods.count(name) != 0;
  return out;
}
