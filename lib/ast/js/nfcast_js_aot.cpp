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
      std::u16string_view s = as_str(v)->s;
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
  if (p->plain && p->code[0].op == OP_AOT) p->direct = f.fn;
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
  if (b.t == T_OBJ ? I.get_named(as_obj(b), name, site, out) : I.get_named_prim(b, name, out)) {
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

int aot_get_method(StateImpl& I, Value b, Str* name, Ins* site) {
  if (AOT_LIKELY(b.t == T_OBJ && as_obj(b)->shape)) {
    Object* o = as_obj(b);
    const StateImpl::Look* e = I.look(o->shape, o, o->proto, name);
    if (AOT_LIKELY(e && e->at >= 0)) {
      const Prop& p = (e->holder ? e->holder : o)->props[static_cast<std::size_t>(e->at)];
      if (AOT_LIKELY(!(p.flags & P_ACCESSOR))) {
        I.aot_ret = p.v;
        return S_OK;
      }
    }
  }
  return aot_get_prop(I, b, name, site);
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

// Lowered functions called by lowered functions nest on the C stack, which is small on some targets and which natives need
// too: past a quarter of what the State may use, or this many calls, the evaluator makes the call and nothing nests.
static const int kAotNest = 64;

AOT_INLINE bool may_nest(StateImpl& I) {
  if (I.aot_depth >= kAotNest || (I.aot_depth % 4 == 0 && I.c_stack_used() > I.S.max_c_stack / 4)) return false;
  if (aot_stress) {
    aot_stress = aot_stress * 1664525u + 1013904223u;
    if (aot_stress >> 30) return false;
  }
  return true;
}

// Runs the frame that was just entered here if it is lowered code from its start; its result is in aot_ret.
static int run_entered(StateImpl& I) {
  Frame* f = I.fp;
  const FuncProto* p = f->code;
  if (p->code[0].op != OP_AOT || f->pc != p->code.data() || f->gen || f->rk != R_NORMAL || !may_nest(I)) return A_RELOAD;
  if (aot_poll(I)) I.collect();
  f->pc = p->code.data() + 1;
  I.aot_depth++;
  int r = p->aot->fn(I, f, 0);
  I.aot_depth--;
  if (r != A_RETURN) return r;
  if (f->construct && !I.construct_result(f, I.aot_ret)) return A_THROW;
  I.fp--;
  return A_RETURN;
}

// What enter_plain and run_entered do, for the call that lowered code makes most: a plain function, lowered from its start.
// -1: not one, or not now; nothing was done.
AOT_INLINE int call_direct(StateImpl& I, Function* fn, int n) {
  FuncProto* p = fn->code;
  if (!p || !p->direct) return -1;
  Value* argv = I.sp - n;
  Value thisv = argv[-1], new_target;
  if (fn->fkind == F_NORMAL || fn->fkind == F_METHOD) {
    if (thisv.t != T_OBJ && !p->strict) {
      if (!thisv.is_nullish()) return -1;
      thisv = ov(I.global);
    }
  } else if (fn->fkind == F_ARROW) {
    thisv = fn->bound_this;
    if (!fn->bound_args.empty()) new_target = fn->bound_args[0];
  } else {
    return -1;
  }
  Frame* f = I.fp + 1;
  if (f > I.deepest || argv + p->need > I.stack_end || !may_nest(I)) return -1;
  for (int i = n < p->nparams ? n : p->nparams; i < p->nlocals; i++) argv[i] = Value();
  I.sp = argv + p->nlocals;
  I.fp = f;
  f->fn = fn;
  f->code = p;
  f->pc = p->code.data() + 1;
  f->base = argv;
  f->thisv = thisv;
  f->new_target = new_target;
  f->rk = R_NORMAL;
  f->construct = f->entry = f->is_gen = false;
  f->aux = 0;
  f->gen = nullptr;
  if (aot_poll(I)) I.collect();
  I.aot_depth++;
  int r = p->direct(I, f, 0);
  I.aot_depth--;
  if (r == A_RETURN) I.fp = f - 1;
  return r;
}

// Any other call.
static int call_other(StateImpl& I, int n, bool is_new, const Value* consts, int what) {
  Value callee = I.sp[-n - 2];
  if (!I.is_callable(callee)) {
    std::string text = what ? utf16_to_utf8(as_str(consts[what - 1])->s) : I.inspect(callee, 1);
    I.throw_type("%s is not a %s", text.c_str(), is_new ? "constructor" : "function");
    return A_THROW;
  }
  Frame* f = I.fp;
  if (!I.do_call(n, R_NORMAL, is_new, is_new ? callee : Value())) return A_THROW;
  if (I.fp != f) return run_entered(I);
  I.aot_ret = *--I.sp;
  return A_RETURN;
}

int aot_new(StateImpl& I, int n, const Value* consts, int what) { return call_other(I, n, true, consts, what); }

int aot_call(StateImpl& I, int n, const Value* consts, int what) {
  Value callee = I.sp[-n - 2];
  if (!I.is_callable(callee)) return call_other(I, n, false, consts, what);
  Function* fn = static_cast<Function*>(as_obj(callee));
  if (fn->fkind == F_NATIVE) {
    if (fn->native == fn_call && n > 0 && I.is_callable(I.sp[-n - 1])) {  // f.call(t, ...) is the call of F itself
      Value* argv = I.sp - n;
      fn = static_cast<Function*>(as_obj(argv[-1]));
      argv[-2] = argv[-1];
      argv[-1] = argv[0];
      for (int i = 1; i < n; i++) argv[i - 1] = argv[i];
      n--, I.sp--;
    } else if (fn->native != fn_call && fn->native != fn_apply && fn->native != gen_resume && fn->realm == I.realm && !I.c_stack_low()) {
      // As do_call does it.
      CallArgs a;
      a.argv = I.sp - n;
      a.this_val = a.argv[-1];
      a.argc = n;
      I.run_depth++;
      NRes res = fn->native(I.S, a, fn->data);
      I.run_depth--;
      if (res.k == NRes::Err) {
        if (!I.has_exc) I.throw_error("Error", "a native function failed without raising an error");
        return A_THROW;
      }
      I.has_exc = false;
      I.aot_ret = res.v;
      return A_RETURN;
    }
  }
  int r = call_direct(I, fn, n);
  return r >= 0 ? r : call_other(I, n, false, consts, what);
}

void aot_init_prop(StateImpl& I, Object* o, Str* name, Value v) {
  if (!I.add_known(o, name, v)) I.set_data(o, name, v, P_DATA);
}

bool aot_init_elem(Object* o, Value kv, Value v) {
  std::uint32_t i;
  if (o->cls != C_ARRAY || kv.t != T_NUM || !is_index_num(kv.n, i)) return false;
  Array* a = static_cast<Array*>(o);
  if (i >= a->elems.size() || a->is_proxy || a->sparse || a->frozen || !a->extensible) return false;
  a->elems[i] = v;
  return true;
}

Value aot_new_object(StateImpl& I, int n) {
  return ov(I.new_object(I.object_proto, n));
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

// ToUint8Clamp: to the nearest integer, ties to even.
static inline std::uint8_t clamp8(double v) {
  if (!(v > 0)) return 0;
  if (v >= 255) return 255;
  const int k = static_cast<int>(v);
  return static_cast<std::uint8_t>(k == v ? k : static_cast<int>(std::nearbyint(v)));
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
    X(K_U8C, std::uint8_t, 0, clamp8(v))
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
