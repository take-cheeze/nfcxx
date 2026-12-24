// nfcast-js: what lowered functions are made of (docs/notes/nfcast-js.md, "Ahead of time"). tools/nfcast-js-aot writes C++
// that includes this header; the engine finds a function's lowered code by the hash of its bytecode when it compiles it.
//
// A lowered function runs one frame from an entry until control leaves it. It keeps the operand stack and the locals in
// C++ variables, writes them back to the frame before anything that can collect, call or leave, and never lets a value
// that only C++ knows of live across a collection: only collect() at its own loop heads frees anything.
#pragma once
#include "nfcast_js_impl.hpp"

namespace nfcast {
namespace js {

struct AotHash {
  std::uint64_t a, b;
};
struct AotFunction {
  AotHash hash;
  AotFn fn;
  const int* entries;  // the instructions it can be entered at, ascending
  int n_entries;
};
struct AotTable {
  const AotFunction* fns;
  int n;
};
// Makes the functions of TABLE available to every State made from now on (the prelude's too). TABLE must outlive them.
void aot_register(const AotTable& table);
AotHash aot_hash(const FuncProto* p);
struct AotStats {
  int attached = 0, compiled = 0;  // functions that found lowered code, functions compiled
};
extern AotStats aot_stats;
extern std::uint32_t aot_stress;  // not 0: the state of a generator that has the evaluator pass by entries at random (tests)

#if defined(__GNUC__) || defined(__clang__)
#define AOT_INLINE inline __attribute__((always_inline))
#define AOT_LIKELY(x) __builtin_expect(!!(x), 1)
#define AOT_COLD __attribute__((cold, noinline))
#else
#define AOT_INLINE inline
#define AOT_LIKELY(x) (x)
#define AOT_COLD
#endif

// What a slow path answers. None of them runs JavaScript, so what lowered code holds in C++ variables needs no rooting.
// S_BAIL: nothing was done, the evaluator must run the instruction (an accessor to call as a frame, a proxy, an object
// to convert). S_OK: the result, if any, is in I.aot_ret.
enum AotSlow : int { S_OK, S_BAIL, S_THROW };

int aot_get_prop(StateImpl& I, Value b, Str* name, Ins* site);
int aot_get_method(StateImpl& I, Value b, Str* name, Ins* site);  // the same, for a property that is likely inherited
int aot_set_prop(StateImpl& I, Value b, Str* name, Ins* site, Value v, bool strict);
int aot_get_elem(StateImpl& I, Value b, Value k);
int aot_set_elem(StateImpl& I, Value b, Value k, Value v, bool strict);
int aot_get_global(StateImpl& I, Str* name, Ins* site);
int aot_binary(StateImpl& I, int op, Value a, Value b);  // OP_ADD and the relational operators
int aot_equals(StateImpl& I, Value a, Value b, bool& r);
// Calls: the operands are on the stack, and so is all that the caller still needs. A_RETURN: done, the result is in
// aot_ret and the caller sets the stack. Any other answer is the caller's to return: another frame may be on top.
int aot_call(StateImpl& I, int n, const Value* consts, int what);
int aot_new(StateImpl& I, int n, const Value* consts, int what);
Value aot_new_object(StateImpl& I, int n);  // with room for N properties
Value aot_array(StateImpl& I, const Value* from, int n);
double aot_mod(double x, double y);
bool aot_ta_num(TypedArrayObj* t, std::uint32_t i, double& out);
bool aot_ta_store(StateImpl& I, TypedArrayObj* t, std::uint32_t i, double v);

AOT_INLINE bool aot_is_i32(double d, std::int32_t& i) {
  if (!(d >= -2147483648.0 && d <= 2147483647.0)) return false;
  i = static_cast<std::int32_t>(d);
  return static_cast<double>(i) == d && (i != 0 || !std::signbit(d));
}
// A number that is an integer in [LO, HI] and not -0: what the lowering takes an integer variable's memory to hold.
AOT_INLINE bool aot_load_int(const Value& v, std::int64_t lo, std::int64_t hi, std::int64_t& out) {
  if (v.t != T_NUM || !(v.n >= static_cast<double>(lo) && v.n <= static_cast<double>(hi))) return false;
  out = static_cast<std::int64_t>(v.n);
  return static_cast<double>(out) == v.n && (out != 0 || !std::signbit(v.n));
}

AOT_INLINE bool aot_poll(StateImpl& I) { return !AOT_LIKELY(!(I.gc_pending || I.S.gc_stress)) && I.run_depth == 1; }
AOT_INLINE Value& aot_cell(Value slot) { return static_cast<Cell*>(slot.p)->v; }
AOT_INLINE bool aot_seq(StateImpl& I, Value a, Value b) {
  if (a.t != b.t) return false;
  if (a.t == T_NUM) return a.n == b.n;
  if (a.t == T_OBJ || (a.t == T_STR && a.p == b.p)) return a.p == b.p;
  return I.strict_equals(a, b);
}
AOT_INLINE bool aot_truthy(StateImpl& I, Value v) {
  if (v.t == T_BOOL) return v.b;
  if (v.t == T_OBJ) return true;
  if (v.t == T_UNDEF || v.t == T_NULL) return false;
  if (v.t == T_NUM) return v.n == v.n && v.n != 0;
  return I.truthy(v);
}

// The property the instruction found the last time (Ins::b), as StateImpl::get_named does it.
AOT_INLINE Prop* aot_cached(Object* o, Str* name, const Ins* site) {
  std::size_t at = static_cast<std::uint32_t>(site->b) - 1u;
  if (AOT_LIKELY(at < o->props.size())) {
    Prop* p = o->props.data() + at;
    if (AOT_LIKELY(p->key == name && !o->is_proxy)) return p;
  }
  return nullptr;
}
// A global by GLOBAL_CACHE: a script's let, const or class (Ins::b below zero), else a data property of the global object.
// WRITE: one that can be assigned.
AOT_INLINE Value* aot_global(StateImpl& I, Str* name, const Ins* site, bool write) {
  if (site->b < 0) {
    Prop* p = I.lexicals->props.data() + (-static_cast<std::ptrdiff_t>(site->b) - 1);
    return p->v.is_uninit() || (write && !(p->flags & P_WRITABLE)) ? nullptr : &p->v;
  }
  Prop* p = aot_cached(I.global, name, site);
  return !p || (p->flags & P_ACCESSOR) || (write && !(p->flags & P_WRITABLE)) ? nullptr : &p->v;
}
AOT_INLINE bool aot_get_fast(Value b, Str* name, const Ins* site, Value& out) {
  if (b.t != T_OBJ) return false;
  Prop* p = aot_cached(as_obj(b), name, site);
  if (!p || (p->flags & P_ACCESSOR)) return false;
  out = p->v;
  return true;
}
AOT_INLINE bool aot_set_fast(Value b, Str* name, const Ins* site, Value v) {
  if (b.t != T_OBJ) return false;
  Prop* p = aot_cached(as_obj(b), name, site);
  if (!p || (p->flags & (P_ACCESSOR | P_WRITABLE)) != P_WRITABLE) return false;
  p->v = v;
  return true;
}
// A property of an object literal: the object is no one else's yet, but the literal may name a property twice.
void aot_init_prop(StateImpl& I, Object* o, Str* name, Value v);
bool aot_init_elem(Object* o, Value kv, Value v);  // false: nothing was done
AOT_INLINE bool aot_length(Value b, std::uint32_t& n) {
  if (b.t == T_OBJ && as_obj(b)->cls == C_ARRAY) {
    n = static_cast<std::uint32_t>(static_cast<Array*>(as_obj(b))->elems.size());
    return true;
  }
  if (b.t == T_STR) {
    n = static_cast<std::uint32_t>(as_str(b)->s.size());
    return true;
  }
  return false;
}

// Where element I of a typed array with a fixed length is; null: not there, or not for the short way to say.
AOT_INLINE std::uint8_t* aot_ta_at(TypedArrayObj* t, std::uint32_t i, unsigned shift) {
  if (AOT_LIKELY(t->length >= 0 && i < static_cast<std::size_t>(t->length) &&
                 t->offset + (static_cast<std::size_t>(t->length) << shift) <= t->buf->bytes.size() && !t->buf->detached))
    return t->buf->bytes.data() + t->offset + (static_cast<std::size_t>(i) << shift);
  return nullptr;
}
// The same for a store.
AOT_INLINE std::uint8_t* aot_ta_to(TypedArrayObj* t, std::uint32_t i, unsigned shift) { return t->buf->immutable ? nullptr : aot_ta_at(t, i, shift); }
AOT_INLINE bool aot_elem_fast(Value b, std::uint32_t i, Value& out) {
  if (b.t != T_OBJ) return false;
  Object* o = as_obj(b);
  if (o->cls == C_ARRAY) {
    Array* a = static_cast<Array*>(o);
    if (i >= a->elems.size() || a->elems[i].is_uninit()) return false;
    out = a->elems[i];
    return true;
  }
  if (o->cls != C_TYPEDARRAY) return false;
  TypedArrayObj* t = static_cast<TypedArrayObj*>(o);
  if (t->kind == K_U8) {
    const std::uint8_t* p = aot_ta_at(t, i, 0);
    if (!p) return false;
    out = Value::number(*p);
    return true;
  }
  double d;
  if (!aot_ta_num(t, i, d)) return false;
  out = Value::number(d);
  return true;
}
// The element's ToInt32, for an instruction that takes nothing else from it.
AOT_INLINE bool aot_elem_i32(Value b, std::uint32_t i, std::int32_t& out) {
  if (b.t != T_OBJ) return false;
  Object* o = as_obj(b);
  if (AOT_LIKELY(o->cls == C_TYPEDARRAY)) {
    TypedArrayObj* t = static_cast<TypedArrayObj*>(o);
    if (t->kind == K_I32 || t->kind == K_U32) {
      const std::uint8_t* p = aot_ta_at(t, i, 2);
      if (!p) return false;
      memcpy(&out, p, 4);
      return true;
    }
    if (t->kind == K_U8) {
      const std::uint8_t* p = aot_ta_at(t, i, 0);
      if (!p) return false;
      out = *p;
      return true;
    }
    double d;
    if (!aot_ta_num(t, i, d)) return false;
    out = num_to_int32(d);
    return true;
  }
  if (o->cls != C_ARRAY) return false;
  Array* a = static_cast<Array*>(o);
  if (i >= a->elems.size() || a->elems[i].t != T_NUM) return false;
  out = num_to_int32(a->elems[i].n);
  return true;
}
AOT_INLINE bool aot_store_array(Object* o, std::uint32_t i, Value v) {
  Array* a = static_cast<Array*>(o);
  if (i >= a->elems.size() || a->elems[i].is_uninit() || a->frozen) return false;
  a->elems[i] = v;
  return true;
}
AOT_INLINE bool aot_store_i32(StateImpl& I, Value b, std::uint32_t i, std::int32_t v) {
  if (b.t != T_OBJ) return false;
  Object* o = as_obj(b);
  if (AOT_LIKELY(o->cls == C_TYPEDARRAY)) {
    TypedArrayObj* t = static_cast<TypedArrayObj*>(o);
    if (t->kind == K_I32 || t->kind == K_U32) {
      std::uint8_t* p = aot_ta_to(t, i, 2);
      if (!p) return false;
      memcpy(p, &v, 4);
      return true;
    }
    if (t->kind == K_U8 || t->kind == K_I8) {
      std::uint8_t* p = aot_ta_to(t, i, 0);
      if (!p) return false;
      *p = static_cast<std::uint8_t>(v);
      return true;
    }
    return aot_ta_store(I, t, i, v);
  }
  return o->cls == C_ARRAY && aot_store_array(o, i, Value::number(v));
}
AOT_INLINE bool aot_store_num(StateImpl& I, Value b, std::uint32_t i, double v) {
  if (b.t != T_OBJ) return false;
  Object* o = as_obj(b);
  if (o->cls == C_TYPEDARRAY) return aot_ta_store(I, static_cast<TypedArrayObj*>(o), i, v);
  return o->cls == C_ARRAY && aot_store_array(o, i, Value::number(v));
}
AOT_INLINE bool aot_store_value(StateImpl& I, Value b, std::uint32_t i, Value v) {
  if (v.t == T_NUM) return aot_store_num(I, b, i, v.n);
  return b.t == T_OBJ && as_obj(b)->cls == C_ARRAY && aot_store_array(as_obj(b), i, v);
}

}  // namespace js
}  // namespace nfcast
