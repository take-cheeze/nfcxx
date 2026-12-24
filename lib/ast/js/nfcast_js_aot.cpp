// nfcast-js: finding a function's lowered code, and the slow paths that code calls (docs/notes/nfcast-js.md, "Ahead of time").
#include "nfcast_js_aot.hpp"

namespace nfcast {
namespace js {

AotStats aot_stats;
std::uint32_t aot_stress = 0;

static std::unordered_map<std::uint64_t, const AotFunction*>& registry() {
  static std::unordered_map<std::uint64_t, const AotFunction*> r;
  return r;
}

void aot_register(const AotTable& table) {
  for (int i = 0; i < table.n; i++) registry()[table.fns[i].hash.a] = &table.fns[i];
}

namespace {
// Two independent 64-bit mixes over the same words: together the identity of a function's code.
struct Mix {
  std::uint64_t a = 0x9e3779b97f4a7c15u, b = 0xc2b2ae3d27d4eb4fu;
  void word(std::uint64_t w) {
    a = (a ^ w) * 0xff51afd7ed558ccdu;
    a ^= a >> 32;
    b = (b + w) * 0xc4ceb9fe1a85ec53u;
    b = (b << 29 | b >> 35) ^ w;
  }
};
}  // namespace

// Everything lowered code takes for granted about the function: its instructions as the compiler made them, its constants
// and the layout of its frame. Its name, lines, and what its nested functions hold are read through the FuncProto.
AotHash aot_hash(const FuncProto* p) {
  Mix m;
  m.word(OP_COUNT);
  m.word(static_cast<std::uint64_t>(p->nlocals));
  m.word(p->code.size());
  for (const Ins& in : p->code) {
    m.word(in.op);
    m.word(static_cast<std::uint32_t>(in.a) | static_cast<std::uint64_t>(static_cast<std::uint32_t>(in.b)) << 32);
  }
  m.word(p->cellvars.size());
  for (int c : p->cellvars) m.word(static_cast<std::uint64_t>(c));
  m.word(p->consts.size());
  for (const Value& v : p->consts) {
    m.word(v.t);
    if (v.t == T_NUM) {
      std::uint64_t bits;
      memcpy(&bits, &v.n, 8);
      m.word(bits);
    } else if (v.t == T_STR) {
      const std::u16string& s = as_str(v)->s;
      m.word(s.size());
      for (char16_t c : s) m.word(c);
    }
  }
  return AotHash{m.a, m.b};
}

bool aot_attach(FuncProto* p) {
  if (registry().empty()) return false;
  aot_stats.compiled++;
  AotHash h = aot_hash(p);
  auto it = registry().find(h.a);
  if (it == registry().end() || it->second->hash.b != h.b) return false;
  const AotFunction& f = *it->second;
  p->aot.reset(new FuncAot);
  p->aot->fn = f.fn;
  for (const Ins& in : p->code) p->aot->ops.push_back(in.op);
  for (int i = 0; i < f.n_entries; i++) p->code[f.entries[i]].op = OP_AOT;
  aot_stats.attached++;
  return true;
}

// ---- slow paths ----

// A proxy on the way: its traps are JavaScript.
static bool meets_proxy(Value b) {
  if (b.t != T_OBJ) return false;
  for (Object* o = as_obj(b); o; o = o->proto)
    if (o->is_proxy) return true;
  return false;
}

int aot_get_prop(StateImpl& I, Value b, Str* name, Ins* site) {
  Value out, getter;
  if (b.t == T_OBJ && I.get_named(as_obj(b), name, site, out)) {
    I.aot_ret = out;
    return S_OK;
  }
  if (meets_proxy(b)) return S_BAIL;
  int r = I.get_prop(b, I.key_atom(name), out, &getter);
  if (r < 0) return S_THROW;
  if (r == 2) return S_BAIL;
  I.aot_ret = out;
  return S_OK;
}

int aot_set_prop(StateImpl& I, Value b, Str* name, Ins* site, Value v, bool strict) {
  if (b.t != T_OBJ) return S_BAIL;
  if (I.set_named(as_obj(b), name, site, v)) return S_OK;
  if (meets_proxy(b) || (v.t == T_OBJ && (name == I.a_length || as_obj(b)->cls == C_TYPEDARRAY))) return S_BAIL;
  Value setter;
  I.strict_put = strict;
  int r = I.put_prop(b, I.key_atom(name), v, &setter);
  return r < 0 ? S_THROW : r == 2 ? S_BAIL : S_OK;
}

// A key whose conversion cannot run JavaScript.
static bool plain_key(Value k) { return k.t != T_OBJ; }

int aot_get_elem(StateImpl& I, Value b, Value kv) {
  if (b.is_nullish() || !plain_key(kv) || meets_proxy(b)) return S_BAIL;
  Key k;
  Value out, getter;
  if (!I.to_key(kv, k)) return S_THROW;
  int r = I.get_prop(b, k, out, &getter);
  if (r < 0) return S_THROW;
  if (r == 2) return S_BAIL;
  I.aot_ret = out;
  return S_OK;
}

int aot_set_elem(StateImpl& I, Value b, Value kv, Value v, bool strict) {
  if (b.t != T_OBJ || !plain_key(kv) || meets_proxy(b)) return S_BAIL;
  std::uint32_t i;
  if (as_obj(b)->cls == C_ARRAY && kv.t == T_NUM && is_index_num(kv.n, i)) {
    Array* a = static_cast<Array*>(as_obj(b));
    if (i <= a->elems.size() && !a->frozen && !a->fixed_len && !a->sparse && a->extensible && a->proto == I.array_proto && I.plain_protos()) {
      if (i == a->elems.size()) a->elems.push_back(v);
      else a->elems[i] = v;
      return S_OK;
    }
  }
  if (v.t == T_OBJ && as_obj(b)->cls == C_TYPEDARRAY) return S_BAIL;
  Key k;
  Value setter;
  if (!I.to_key(kv, k)) return S_THROW;
  if (v.t == T_OBJ && !k.is_index && k.atom == I.a_length) return S_BAIL;
  I.strict_put = strict;
  int r = I.put_prop(b, k, v, &setter);
  return r < 0 ? S_THROW : r == 2 ? S_BAIL : S_OK;
}

int aot_get_global(StateImpl& I, Str* name, Ins* site) {
  if (Prop* lx = I.find_own(I.lexicals, name)) {
    if (lx->v.is_uninit()) return S_BAIL;
    site->b = -static_cast<std::int32_t>(lx - I.lexicals->props.data()) - 1;
    I.aot_ret = lx->v;
    return S_OK;
  }
  Prop* p = I.find_own(I.global, name);
  if (!p || (p->flags & P_ACCESSOR)) return S_BAIL;
  site->b = static_cast<std::int32_t>(p - I.global->props.data()) + 1;
  I.aot_ret = p->v;
  return S_OK;
}

int aot_binary(StateImpl& I, int op, Value a, Value b) {
  if (a.t == T_OBJ || b.t == T_OBJ) return S_BAIL;
  return I.aot_binary(op, a, b) ? S_OK : S_THROW;
}

int aot_equals(StateImpl& I, Value a, Value b, bool& r) {
  if ((a.t == T_OBJ) != (b.t == T_OBJ) && !a.is_nullish() && !b.is_nullish()) return S_BAIL;
  return I.loose_equals(a, b, r) ? S_OK : S_THROW;
}

bool aot_call(StateImpl& I, int n, bool is_new, const Value* consts, int what) {
  Value callee = I.sp[-n - 2];
  if (!I.is_callable(callee)) {
    std::string text = what ? utf16_to_utf8(as_str(consts[what - 1])->s) : I.inspect(callee, 1);
    return I.throw_type("%s is not a %s", text.c_str(), is_new ? "constructor" : "function");
  }
  return I.do_call(n, R_NORMAL, is_new, is_new ? callee : Value());
}

Value aot_array(StateImpl& I, const Value* from, int n) {
  Array* a = I.new_array(0);
  a->elems.assign(from, from + n);
  return ov(a);
}

double aot_mod(double x, double y) {
  if (x >= 1 && y >= 1 && x <= 2147483647.0 && y <= 2147483647.0) {
    std::int32_t a = static_cast<std::int32_t>(x), b = static_cast<std::int32_t>(y);
    if (a == x && b == y) return a % b;
  }
  return std::fmod(x, y);
}

bool aot_ta_num(TypedArrayObj* t, std::uint32_t i, double& out) {
  const std::uint8_t* p;
  switch (t->kind) {
#define X(KIND, TYPE, SHIFT)          \
  case KIND: {                        \
    if (!(p = aot_ta_at(t, i, SHIFT))) return false; \
    TYPE v;                           \
    memcpy(&v, p, sizeof v);          \
    out = v;                          \
    return true;                      \
  }
    X(K_I8, std::int8_t, 0)
    X(K_U8, std::uint8_t, 0)
    X(K_U8C, std::uint8_t, 0)
    X(K_I16, std::int16_t, 1)
    X(K_U16, std::uint16_t, 1)
    X(K_I32, std::int32_t, 2)
    X(K_U32, std::uint32_t, 2)
    X(K_F32, float, 2)
    X(K_F64, double, 3)
#undef X
    default: return false;
  }
}

bool aot_ta_store(StateImpl& I, TypedArrayObj* t, std::uint32_t i, double v) {
  std::uint8_t* p;
  switch (t->kind) {
#define X(KIND, TYPE, SHIFT, EXPR)                   \
  case KIND: {                                       \
    if (!(p = aot_ta_to(t, i, SHIFT))) return false; \
    TYPE e = static_cast<TYPE>(EXPR);                \
    memcpy(p, &e, sizeof e);                         \
    return true;                                     \
  }
    X(K_I8, std::uint8_t, 0, num_to_int32(v))
    X(K_U8, std::uint8_t, 0, num_to_int32(v))
    X(K_I16, std::uint16_t, 1, num_to_int32(v))
    X(K_U16, std::uint16_t, 1, num_to_int32(v))
    X(K_I32, std::int32_t, 2, num_to_int32(v))
    X(K_U32, std::int32_t, 2, num_to_int32(v))
    X(K_F32, float, 2, v)
    X(K_F64, double, 3, v)
#undef X
    case K_I64:
    case K_U64: return false;  // a TypeError
    default: return ta_put_index(I, t, i, Value::number(v));  // a number converts without running JavaScript
  }
}

}  // namespace js
}  // namespace nfcast
