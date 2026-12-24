// nfcast-js: the built-in objects (Object, Function, Array, the errors, Map, Set, iterators, the globals), the prelude of
// built-ins written in JavaScript, and State setup (docs/notes/nfcast-js.md).
#include <algorithm>
#include <cctype>
#include <chrono>

#include "nfcast_js_impl.hpp"

namespace nfcast {
namespace js {

#define FN(name) static NRes name(State& S, const CallArgs& a, void* data)
#define TRY(x) \
  do {         \
    if (!(x)) return NRes::err(); \
  } while (0)

Object* proto_for(StateImpl& I, const CallArgs& a, Object* dflt) {
  if (a.new_target.t == T_OBJ) {
    Value pv = I.get_data(as_obj(a.new_target), I.a_prototype);
    if (pv.t != T_OBJ && !I.get(a.new_target, I.a_prototype, pv)) return nullptr;
    if (pv.t == T_OBJ) return as_obj(pv);
    if (as_obj(a.new_target)->is_proxy && !I.proxy_live(as_obj(a.new_target))) return nullptr;
    if (!I.realms.empty()) return I.counterpart(dflt, I.realm_of(as_obj(a.new_target)));
  }
  return dflt;
}

Function* def_ctor(StateImpl& I, const char* name, NativeFn fn, int length, Object* proto) {
  Function* f = I.new_native(name, fn, length);
  f->ctor = true;
  I.set_data(f, I.a_prototype, ov(proto), 0);
  I.set_data(proto, I.a_constructor, ov(f), P_WRITABLE | P_CONFIG);
  I.set_data(I.global, name, ov(f));
  return f;
}

static Value str_of(StateImpl& I, const std::string& s) { return sv(I.new_str_utf8(s)); }

// A relative index argument (negative counts from the end) clamped to [0, len]; DFLT when the argument is undefined.
static bool rel_arg(StateImpl& I, Value v, double len, double dflt, double& out) {
  if (v.is_undefined()) {
    out = dflt;
    return true;
  }
  if (!I.to_integer(v, out)) return false;
  out = out < 0 ? std::max(len + out, 0.0) : std::min(out, len);
  return true;
}

// ---- Object ----

FN(object_ctor) {
  StateImpl& I = *S.I;
  Prop* own = I.find_own(I.object_proto, I.a_constructor);
  if (a[0].is_nullish() || (a.new_target.t == T_OBJ && own && a.new_target.p != own->v.p)) {  // a subclass takes no object
    Object* proto = proto_for(I, a, I.object_proto);
    TRY(proto);
    return NRes::ret(ov(I.new_object(proto)));
  }
  Object* o;
  TRY(I.to_object(a[0], o));
  return NRes::ret(ov(o));
}

static bool obj_arg(StateImpl& I, Value v, Object*& o, const char* what) {
  if (v.t != T_OBJ) return I.throw_type("%s called on non-object", what);
  o = as_obj(v);
  return true;
}

// Object.keys (0), values (1), entries (2).
FN(object_keys) {
  StateImpl& I = *S.I;
  Object* o;
  TRY(I.to_object(a[0], o));
  int what = static_cast<int>(reinterpret_cast<std::intptr_t>(data));
  std::vector<Value> keys;
  TRY(I.own_keys(o, keys, what == 0, true, false));
  Array* r = I.new_array();
  for (Value k : keys) {
    if (what == 0) {
      r->elems.push_back(k);
      continue;
    }
    Value v;
    std::uint8_t fl = 0;  // looked at one by one: a getter may change the ones after it
    int have = I.get_own(o, I.key_of(as_str(k)), v, &fl);
    TRY(have >= 0);
    if (!have || !(fl & P_ENUM)) continue;
    TRY(I.get_prop(ov(o), I.key_of(as_str(k)), v) >= 0);
    if (what == 1) {
      r->elems.push_back(v);
    } else {
      Array* pair = I.new_array(2);
      pair->elems[0] = k;
      pair->elems[1] = v;
      r->elems.push_back(ov(pair));
    }
  }
  return NRes::ret(ov(r));
}

FN(object_assign) {
  StateImpl& I = *S.I;
  Object* t;
  TRY(I.to_object(a[0], t));
  for (int i = 1; i < a.argc; i++) {
    if (a.argv[i].is_nullish()) continue;
    Object* src;
    TRY(I.to_object(a.argv[i], src));
    std::vector<Value> keys;
    TRY(I.own_keys(src, keys, false, true, true));
    for (Value kv : keys) {
      Key k;
      Value v;
      TRY(I.to_key(kv, k));
      std::uint8_t fl = 0;
      int have = I.get_own(src, k, v, &fl);
      TRY(have >= 0);
      if (!have || !(fl & P_ENUM)) continue;
      TRY(I.get_prop(ov(src), k, v) >= 0);
      TRY(I.put_strict(ov(t), k, v));
    }
  }
  return NRes::ret(ov(t));
}

// Defines K on O from a property descriptor object.
bool define_from_desc(StateImpl& I, Object* o, const Key& k, Value desc, bool* rejected) {
  auto same_value = [&](Value x, Value y) {
    if (x.t == T_NUM && y.t == T_NUM) return (x.n != x.n && y.n != y.n) || (x.n == y.n && std::signbit(x.n) == std::signbit(y.n));
    return I.strict_equals(x, y);
  };
  if (rejected) *rejected = false;
  if (desc.t != T_OBJ) return I.throw_type("Property description must be an object: %s", I.inspect(desc, 1).c_str());
  if (o->is_proxy) {
    Value extra[2] = {I.key_value(k), desc}, r;
    if (!I.px_call(o, "pxDefine", extra, 2, r)) return false;
    if (I.truthy(r)) return true;
    if (!rejected) return I.throw_type("'defineProperty' on proxy: trap returned falsish for property %s", I.inspect(I.key_value(k), 0).c_str());
    *rejected = true;
    return true;
  }
  bool typed = o->cls == C_TYPEDARRAY && (k.is_index || I.ta_no_element(o, k));
  if (as_obj(desc)->is_proxy) {  // read once, through its traps, into a plain object
    if (!I.call(I.get_data(I.generics, I.intern_ascii("toDesc")), Value(), &desc, 1, desc)) return false;
  }
  Value cur;
  std::uint8_t fl = 0;
  int have = I.get_own(o, k, cur, &fl);
  if (!have) fl = 0;
  Value get, set, value, flag;
  Object* d = as_obj(desc);
  bool has_get = I.has_prop(d, I.key_atom(I.a_get)), has_set = I.has_prop(d, I.key_atom(I.a_set));
  bool has_value = I.has_prop(d, I.key_atom(I.a_value));
  struct {
    Str* name;
    std::uint8_t bit;
  } attrs[] = {{I.a_enumerable, P_ENUM}, {I.a_configurable, P_CONFIG}, {I.a_writable, P_WRITABLE}};
  std::uint8_t old = fl;
  for (auto& at : attrs)
    if (I.has_prop(d, I.key_atom(at.name))) {
      if (!I.get(desc, at.name, flag)) return false;
      fl = I.truthy(flag) ? fl | at.bit : fl & ~at.bit;
    }
  bool accessor = has_get || has_set;
  if (accessor && (has_value || I.has_prop(d, I.key_atom(I.a_writable)))) return I.throw_type("Invalid property descriptor. Cannot both specify accessors and a value or writable attribute");
  if (accessor) {
    if (!I.get(desc, I.a_get, get) || !I.get(desc, I.a_set, set)) return false;
    if ((has_get && !get.is_undefined() && !I.is_callable(get)) || (has_set && !set.is_undefined() && !I.is_callable(set)))
      return I.throw_type("Getter or setter must be a function: %s", I.inspect(has_get && !I.is_callable(get) ? get : set, 1).c_str());
  }
  if (has_value && !I.get(desc, I.a_value, value)) return false;
  // What the object refuses: a new property when it is not extensible, a change to a non-configurable one.
  bool no = false;
  if (typed) {
    no = !have || accessor || (fl & P_ALL) != (old & P_ALL);
    if (!no && !(old & P_WRITABLE)) no = has_value && !same_value(value, cur);
    else if (!no) return !has_value || ta_put_index(I, o, k.index, value);
    if (!no) return true;
    if (!rejected) return I.throw_type("Cannot redefine property: %s", I.inspect(I.key_value(k), 0).c_str());
    *rejected = true;
    return true;
  }
  if (o->cls == C_ARRAY && !k.is_index && k.atom == I.a_length && has_value) {  // a wrong length is a RangeError before anything else
    double n, again;
    if (!I.to_number(value, again)) return false;  // converted twice, which may have changed the array
    std::uint32_t whole;
    if (!I.to_number(value, n)) return false;
    if (n != 4294967295.0 && !is_index_num(n, whole)) return I.throw_error("RangeError", "Invalid array length");
    value = Value::number(n);
    I.get_own(o, k, cur, &old);
    if (!I.has_prop(d, I.key_atom(I.a_writable))) fl = (fl & ~P_WRITABLE) | (old & P_WRITABLE);
  }
  if (!have) {
    no = !o->extensible || (o->cls == C_ARRAY && k.is_index && static_cast<Array*>(o)->fixed_len && k.index >= static_cast<Array*>(o)->elems.size());
  } else if (!(old & P_CONFIG)) {
    bool was_acc = have == 2, to_acc = accessor || (was_acc && !has_value && !I.has_prop(d, I.key_atom(I.a_writable)));
    if ((fl & P_CONFIG) || ((fl ^ old) & P_ENUM) || was_acc != to_acc) no = true;
    else if (was_acc) {
      Accessor* acc = static_cast<Accessor*>(cur.p);
      no = (has_get && !I.strict_equals(get, acc->get)) || (has_set && !I.strict_equals(set, acc->set));
    } else if (!(old & P_WRITABLE)) {
      bool same = !has_value || same_value(value, cur);
      no = (fl & P_WRITABLE) || !same;
    }
  }
  if (no) {
    if (rejected) {
      *rejected = true;
      return true;
    }
    return I.throw_type("Cannot redefine property: %s", I.inspect(I.key_value(k), 0).c_str());
  }
  if (o->cls == C_ARRAY && !k.is_index && k.atom == I.a_length) {
    Array* arr = static_cast<Array*>(o);
    bool ok = true;
    if (has_value && !I.set_array_length(arr, value, ok)) return false;
    if (!(fl & P_WRITABLE)) arr->fixed_len = true;
    if (ok) return true;
    if (!rejected) return I.throw_type("Cannot redefine property: length");
    *rejected = true;
    return true;
  }
  if (accessor) {
    Accessor* acc;
    if (have == 2) {
      acc = static_cast<Accessor*>(cur.p);
    } else {
      acc = new Accessor;
      I.link(acc, G_ACC);
    }
    if (has_get) acc->get = get;
    if (has_set) acc->set = set;
    return I.define_own(o, k, mk(T_OBJ, acc), (fl & ~P_WRITABLE) | P_ACCESSOR);
  }
  if (!has_value && have == 1) value = cur;
  if (have == 2 && !has_value && !I.has_prop(d, I.key_atom(I.a_writable))) return I.define_own(o, k, cur, fl | P_ACCESSOR);
  return I.define_own(o, k, value, fl & ~P_ACCESSOR);
}

FN(object_defineProperty) {
  StateImpl& I = *S.I;
  Object* o = nullptr;
  Key k;
  TRY(obj_arg(I, a[0], o, "Object.defineProperty"));
  TRY(I.to_key(a[1], k));
  TRY(define_from_desc(I, o, k, a[2], nullptr));
  return NRes::ret(a[0]);
}

static bool define_all(StateImpl& I, Object* o, Value props) {
  if (props.t != T_OBJ) {  // ToObject: a primitive has no properties to define (a string's indices are not descriptors)
    Object* boxed;
    if (!I.to_object(props, boxed)) return false;
    props = ov(boxed);
  }
  std::vector<Value> keys;
  bool proxy = as_obj(props)->is_proxy;  // asked about each property when its turn comes
  if (!I.own_keys(as_obj(props), keys, !proxy, true, true)) return false;
  for (Value kv : keys) {
    Key k;
    Value d;
    if (!I.to_key(kv, k)) return false;
    if (proxy) {
      std::uint8_t fl = 0;
      int have = I.get_own(as_obj(props), k, d, &fl);
      if (have < 0) return false;
      if (!have || !(fl & P_ENUM)) continue;
    }
    if (I.get_prop(props, k, d) < 0 || !define_from_desc(I, o, k, d, nullptr)) return false;
  }
  return true;
}

FN(object_defineProperties) {
  StateImpl& I = *S.I;
  Object* o = nullptr;
  TRY(obj_arg(I, a[0], o, "Object.defineProperties"));
  TRY(define_all(I, o, a[1]));
  return NRes::ret(a[0]);
}

FN(object_create) {
  StateImpl& I = *S.I;
  if (a[0].t != T_OBJ && !a[0].is_null()) {
    I.throw_type("Object prototype may only be an Object or null: %s", I.inspect(a[0], 1).c_str());
    return NRes::err();
  }
  Object* o = I.new_object(a[0].t == T_OBJ ? as_obj(a[0]) : nullptr);
  if (!a[1].is_undefined()) TRY(define_all(I, o, a[1]));
  return NRes::ret(ov(o));
}

FN(object_getPrototypeOf) {
  StateImpl& I = *S.I;
  Object* o = a[0].t == T_OBJ ? nullptr : I.proto_of(a[0]);
  if (a[0].is_nullish()) {
    I.throw_type("Cannot convert undefined or null to object");
    return NRes::err();
  }
  if (a[0].t == T_OBJ) TRY(I.get_proto(as_obj(a[0]), o));
  return NRes::ret(o ? ov(o) : Value::null());
}

// O.[[SetPrototypeOf]](P), P null for none, of an object that is no proxy: throws when it is refused.
static bool set_proto(StateImpl& I, Object* o, Object* p) {
  if (o->proto == p) return true;
  if (o == I.object_proto) return I.throw_type("Immutable prototype object 'Object.prototype' cannot have their prototype set");
  if (!o->extensible) return I.throw_type("%s is not extensible", I.inspect(ov(o), 1).c_str());
  for (Object* q = p; q && !q->is_proxy; q = q->proto)
    if (q == o) return I.throw_type("Cyclic __proto__ value");
  o->proto = p;
  return true;
}

FN(object_setPrototypeOf) {
  StateImpl& I = *S.I;
  if (a[0].is_nullish()) return S.error("TypeError", "Object.setPrototypeOf called on null or undefined");
  if (a[1].t != T_OBJ && !a[1].is_null()) return S.error("TypeError", "Object prototype may only be an Object or null: " + I.inspect(a[1], 1));
  if (a[0].t == T_OBJ && as_obj(a[0])->is_proxy && (a[1].t == T_OBJ || a[1].is_null())) {
    Value r, pv = a[1];
    TRY(I.px_call(as_obj(a[0]), "pxSetProto", &pv, 1, r));
    if (!I.truthy(r)) return S.error("TypeError", "'setPrototypeOf' on proxy: trap returned falsish");
    return NRes::ret(a[0]);
  }
  if (a[0].t == T_OBJ) {
    TRY(set_proto(I, as_obj(a[0]), a[1].t == T_OBJ ? as_obj(a[1]) : nullptr));
  }
  return NRes::ret(a[0]);
}

FN(object_getOwnPropertyNames) {
  StateImpl& I = *S.I;
  Object* o;
  TRY(I.to_object(a[0], o));
  Array* r = I.new_array();
  bool symbols = data != nullptr;
  TRY(I.own_keys(o, r->elems, false, !symbols, symbols));
  return NRes::ret(ov(r));
}

// The descriptor object of O's own K, or undefined.
bool own_descriptor(StateImpl& I, Object* o, const Key& k, Value& out) {
  Value v;
  std::uint8_t fl = 0;
  int r = I.get_own(o, k, v, &fl);
  if (r < 0) return false;
  out = Value();
  if (!r) return true;
  Object* d = I.new_object();
  if (r == 2) {
    I.add_prop(d, I.a_get, static_cast<Accessor*>(v.p)->get, P_ALL);
    I.add_prop(d, I.a_set, static_cast<Accessor*>(v.p)->set, P_ALL);
  } else {
    I.add_prop(d, I.a_value, v, P_ALL);
    I.add_prop(d, I.a_writable, Value::boolean(fl & P_WRITABLE), P_ALL);
  }
  I.add_prop(d, I.a_enumerable, Value::boolean(fl & P_ENUM), P_ALL);
  I.add_prop(d, I.a_configurable, Value::boolean(fl & P_CONFIG), P_ALL);
  out = ov(d);
  return true;
}
FN(object_getOwnPropertyDescriptor) {
  Object* o;
  Key k;
  Value r;
  TRY(S.I->to_object(a[0], o));
  TRY(S.I->to_key(a[1], k));
  TRY(own_descriptor(*S.I, o, k, r));
  return NRes::ret(r);
}

// Object.freeze (data 3), seal (2), preventExtensions (1): array elements stay writable (they have no attributes).
FN(object_freeze) {
  StateImpl& I = *S.I;
  if (a[0].t != T_OBJ) return NRes::ret(a[0]);
  Object* o = as_obj(a[0]);
  int level = static_cast<int>(reinterpret_cast<std::intptr_t>(data));
  if (o->is_proxy) {
    Value args[2] = {a[0], Value::number(level)}, r;
    TRY(I.call(I.get_data(I.generics, I.intern_ascii("pxFreeze")), Value(), args, 2, r));
    return NRes::ret(a[0]);
  }
  if (o->cls == C_FUNCTION && !static_cast<Function*>(o)->materialized) I.materialize(static_cast<Function*>(o));
  if (level >= 2 && ta_fixed_length(o) && o->cls == C_TYPEDARRAY && ta_length(o) > 0) o->extensible = false;  // what comes before the failure below stays
  if (level == 3 && o->cls == C_TYPEDARRAY && !ta_can_freeze(o)) return S.error("TypeError", "Cannot freeze array buffer views with elements");
  if (!ta_fixed_length(o)) return S.error("TypeError", "Cannot make a typed array of a resizable buffer non-extensible");
  if (level == 2 && o->cls == C_TYPEDARRAY && ta_length(o) > 0) return S.error("TypeError", "Cannot seal array buffer views with elements");
  o->extensible = false;
  if (o->cls == C_ARRAY || o->cls == C_ARGUMENTS) {
    if (level >= 2) static_cast<Array*>(o)->sealed = true;
    if (level == 3) static_cast<Array*>(o)->frozen = true;
  }
  if (level >= 2)
    for (Prop& p : o->props) {
      if (is_private(p)) continue;
      p.flags &= ~P_CONFIG;
      if (level == 3 && !(p.flags & P_ACCESSOR)) p.flags &= ~P_WRITABLE;
    }
  return NRes::ret(a[0]);
}

FN(object_isFrozen) {
  int level = static_cast<int>(reinterpret_cast<std::intptr_t>(data));
  if (a[0].t != T_OBJ) return NRes::ret(Value::boolean(level != 0));
  Object* o = as_obj(a[0]);
  if (o->is_proxy) {
    StateImpl& I = *S.I;
    Value args[2] = {a[0], Value::number(level)}, r;
    TRY(I.call(I.get_data(I.generics, I.intern_ascii("pxIsFrozen")), Value(), args, 2, r));
    return NRes::ret(r);
  }
  if (level == 0) return NRes::ret(Value::boolean(o->extensible));
  bool r = !o->extensible;
  if (o->cls == C_ARRAY || o->cls == C_ARGUMENTS) {
    Array* arr = static_cast<Array*>(o);
    bool any = false;
    for (Value& e : arr->elems) any |= !e.is_uninit();
    if (any && !(level == 3 ? arr->frozen : arr->sealed)) r = false;
    if (level == 3 && o->cls == C_ARRAY && !arr->frozen) r = false;
  }
  if (o->cls == C_TYPEDARRAY && ta_length(o) > 0) r = false;
  for (Prop& p : o->props) {
    if (is_private(p)) continue;
    if (p.flags & P_CONFIG) r = false;
    if (level == 3 && !(p.flags & P_ACCESSOR) && (p.flags & P_WRITABLE)) r = false;
  }
  return NRes::ret(Value::boolean(r));
}

FN(object_is) {
  StateImpl& I = *S.I;
  Value x = a[0], y = a[1];
  if (x.t == T_NUM && y.t == T_NUM) {
    if (x.n != x.n && y.n != y.n) return NRes::ret(Value::boolean(true));
    if (x.n == 0 && y.n == 0) return NRes::ret(Value::boolean(std::signbit(x.n) == std::signbit(y.n)));
  }
  return NRes::ret(Value::boolean(I.strict_equals(x, y)));
}

FN(object_hasOwnProperty) {
  StateImpl& I = *S.I;
  Object* o;
  Key k;
  TRY(I.to_key(a[0], k));
  TRY(I.to_object(a.this_val, o));
  Value own;
  int have = I.get_own(o, k, own);
  if (have < 0) return NRes::err();
  return NRes::ret(Value::boolean(have != 0));
}

FN(object_hasOwn) {
  StateImpl& I = *S.I;
  Object* o;
  Key k;
  TRY(I.to_object(a[0], o));
  TRY(I.to_key(a[1], k));
  Value own;
  int have = I.get_own(o, k, own);
  if (have < 0) return NRes::err();
  return NRes::ret(Value::boolean(have != 0));
}

FN(object_propertyIsEnumerable) {
  StateImpl& I = *S.I;
  Object* o;
  Key k;
  TRY(I.to_key(a[0], k));
  TRY(I.to_object(a.this_val, o));
  Value v;
  std::uint8_t fl = 0;
  int have = I.get_own(o, k, v, &fl);
  if (have < 0) return NRes::err();
  return NRes::ret(Value::boolean(have && (fl & P_ENUM)));
}

FN(object_isPrototypeOf) {
  if (a[0].t == T_OBJ && a.this_val.is_nullish()) return S.error("TypeError", "Cannot convert undefined or null to object");
  if (a[0].t != T_OBJ || a.this_val.t != T_OBJ) return NRes::ret(Value::boolean(false));
  Object* p = nullptr;
  TRY(S.I->get_proto(as_obj(a[0]), p));
  while (p) {
    if (p == as_obj(a.this_val)) return NRes::ret(Value::boolean(true));
    TRY(S.I->get_proto(p, p));
  }
  return NRes::ret(Value::boolean(false));
}

FN(object_toString) {
  StateImpl& I = *S.I;
  const char* tag = "Object";
  if (a.this_val.is_undefined()) tag = "Undefined";
  else if (a.this_val.is_null()) tag = "Null";
  else if (a.this_val.t == T_STR) tag = "String";
  else if (a.this_val.t == T_NUM) tag = "Number";
  else if (a.this_val.t == T_BOOL) tag = "Boolean";
  else if (a.this_val.t == T_OBJ) {
    switch (as_obj(a.this_val)->cls) {
      case C_ARRAY: tag = "Array"; break;
      case C_PROXY: {
        bool arr = false;
        TRY(I.is_array_deep(a.this_val, arr));
        if (arr) tag = "Array";
        break;
      }
      case C_ARGUMENTS: tag = "Arguments"; break;
      case C_FUNCTION: tag = "Function"; break;
      case C_ERROR: tag = "Error"; break;
      case C_DATE: tag = "Date"; break;
      case C_REGEXP: tag = "RegExp"; break;
      case C_BOOLEAN: tag = "Boolean"; break;
      case C_NUMBER: tag = "Number"; break;
      case C_STRING: tag = "String"; break;
      default: break;
    }
  }
  if (!a.this_val.is_nullish()) {
    Value t;
    TRY(I.get(a.this_val, I.sym_toStringTag, t));
    if (t.t == T_STR) return NRes::ret(sv(I.new_str(u"[object " + as_str(t)->s + u"]")));
  }
  return NRes::ret(str_of(I, std::string("[object ") + tag + "]"));
}

FN(object_valueOf) {
  StateImpl& I = *S.I;
  Object* o;
  TRY(I.to_object(a.this_val, o));
  return NRes::ret(ov(o));
}

FN(object_proto_get) {
  StateImpl& I = *S.I;
  if (a.this_val.is_nullish()) return S.error("TypeError", "Object.prototype.__proto__ called on null or undefined");
  Object* o = a.this_val.t == T_OBJ ? nullptr : I.proto_of(a.this_val);
  if (a.this_val.t == T_OBJ) TRY(I.get_proto(as_obj(a.this_val), o));
  return NRes::ret(o ? ov(o) : Value::null());
}

FN(object_proto_set) {
  if (a.this_val.is_nullish()) return S.error("TypeError", "Object.prototype.__proto__ called on null or undefined");
  if (a.this_val.t == T_OBJ && as_obj(a.this_val)->is_proxy && (a[0].t == T_OBJ || a[0].is_null())) {
    Value r, pv = a[0];
    TRY(S.I->px_call(as_obj(a.this_val), "pxSetProto", &pv, 1, r));
    if (!S.I->truthy(r)) return S.error("TypeError", "'setPrototypeOf' on proxy: trap returned falsish");
    return NRes::ret();
  }
  if (a.this_val.t == T_OBJ && (a[0].t == T_OBJ || a[0].is_null())) TRY(set_proto(*S.I, as_obj(a.this_val), a[0].t == T_OBJ ? as_obj(a[0]) : nullptr));
  return NRes::ret();
}

// ---- Function ----

// Only reached when `call` / `apply` is itself called in an unusual way (do_call handles the ordinary calls in place).
NRes fn_call(State& S, const CallArgs& a, void*) {
  Value r;
  if (!S.I->call(a.this_val, a[0], a.argc > 1 ? a.argv + 1 : nullptr, a.argc > 1 ? a.argc - 1 : 0, r)) return NRes::err();
  return NRes::ret(r);
}

NRes fn_apply(State& S, const CallArgs& a, void*) {
  StateImpl& I = *S.I;
  // The argument list is read by index (an array-like), never iterated. do_call has the same for a call from bytecode.
  std::vector<Value> items;
  Value list = a[1];
  if (list.t == T_OBJ && (as_obj(list)->cls == C_ARRAY || as_obj(list)->cls == C_ARGUMENTS) && !static_cast<Array*>(as_obj(list))->sparse) {
    for (Value& e : static_cast<Array*>(as_obj(list))->elems) items.push_back(e.is_uninit() ? Value() : e);
  } else if (list.t == T_OBJ) {
    Value lv;
    double len;
    if (!I.get(list, I.a_length, lv) || !I.to_integer(lv, len)) return NRes::err();
    for (double i = 0; i < len; i++) {
      Value e;
      if (I.get_prop(list, I.key_index(static_cast<std::uint32_t>(i)), e) < 0) return NRes::err();
      items.push_back(e);
    }
  } else if (!list.is_nullish()) {
    return S.error("TypeError", "CreateListFromArrayLike called on non-object");
  }
  Value r;
  if (!I.call(a.this_val, a[0], items.data(), static_cast<int>(items.size()), r)) return NRes::err();
  return NRes::ret(r);
}

FN(function_bind) {
  StateImpl& I = *S.I;
  if (!I.is_callable(a.this_val)) return S.error("TypeError", "Bind must be called on a function");
  Function* target = static_cast<Function*>(as_obj(a.this_val));
  Function* f = I.new_function(F_BOUND);
  f->target = target;
  f->bound_this = a[0];
  TRY(I.get_proto(target, f->proto));
  for (int i = 1; i < a.argc; i++) f->bound_args.push_back(a.argv[i]);
  if (!target->materialized && !target->is_proxy) {
    f->length = std::max(0, target->length - std::max(0, a.argc - 1));
    f->name = I.new_str(u"bound " + (target->name ? target->name->s.get() : std::u16string()));
    return NRes::ret(ov(f));
  }
  double len = 0;
  Value own, name;
  int have = I.get_own(target, I.key_atom(I.a_length), own);
  TRY(have >= 0);
  if (have) TRY(I.get(a.this_val, I.a_length, own));
  if (have && own.t == T_NUM && own.n == own.n) len = std::max(0.0, std::trunc(own.n) - std::max(0, a.argc - 1));
  TRY(I.get(a.this_val, I.a_name, name));
  f->name = I.new_str(u"bound " + (name.t == T_STR ? as_str(name)->s.get() : std::u16string()));
  I.materialize(f);
  I.set_data(f, "length", Value::number(len), P_CONFIG);
  return NRes::ret(ov(f));
}

FN(function_toString) {
  StateImpl& I = *S.I;
  if (!I.is_callable(a.this_val)) return S.error("TypeError", "Function.prototype.toString requires that 'this' be a Function");
  Function* f = static_cast<Function*>(as_obj(a.this_val));
  if (f->code && f->code->source && f->code->src_pos >= 0)
    return NRes::ret(str_of(I, f->code->source->substr(f->code->src_pos, f->code->src_end - f->code->src_pos)));
  // Without source text (natives, bound functions) only a name that is an identifier is shown.
  std::string name = f->name ? utf16_to_utf8(f->name->s) : std::string();
  bool ident = !name.empty();
  for (char c : name) ident = ident && (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$');
  return NRes::ret(str_of(I, "function " + (ident ? name : std::string()) + "() { [native code] }"));
}

// Runs SRC as a script for `eval` and `Function`.
static bool run_source(StateImpl& I, const std::string& src, const char* filename, Value& out, bool is_eval = false) {
  FuncProto* p = I.compile(src, filename, is_eval);
  if (!p) return false;
  return I.call(ov(I.new_closure(p)), ov(I.global), nullptr, 0, out);
}

FN(function_ctor) {
  StateImpl& I = *S.I;
  std::string params, body;
  for (int i = 0; i < a.argc; i++) {
    std::string s;
    TRY(S.to_string(a.argv[i], &s));
    if (i == a.argc - 1) {
      body = s;
    } else {
      if (!params.empty()) params += ",";
      params += s;
    }
  }
  // data: which constructor this is (Function, GeneratorFunction, AsyncFunction, AsyncGeneratorFunction)
  static const char* const kinds[] = {"function", "function*", "async function", "async function*"};
  Value r;
  // Parameters are parsed alone too: they may not end the list, or hide its end in a comment, a string or a template.
  if (params.find_first_of("/`(){}") != std::string::npos) TRY(run_source(I, std::string("(") + kinds[reinterpret_cast<std::intptr_t>(data)] + " anonymous(" + params + "\n) {\n})", "<Function>", r));
  TRY(run_source(I, std::string("(") + kinds[reinterpret_cast<std::intptr_t>(data)] + " anonymous(" + params + "\n) {\n" + body + "\n})", "<Function>", r));
  if (a.new_target.t == T_OBJ && r.t == T_OBJ) {
    Object* proto = proto_for(I, a, as_obj(r)->proto);
    if (!proto) return NRes::err();
    as_obj(r)->proto = proto;
  }
  return NRes::ret(r);
}

// Indirect eval: the code runs against the global object, not the caller's scope.
FN(global_eval) {
  StateImpl& I = *S.I;
  if (a[0].t != T_STR) return NRes::ret(a[0]);
  Value r;
  TRY(run_source(I, utf16_to_utf8(as_str(a[0])->s), "<eval>", r, true));
  return NRes::ret(r);
}

FN(function_proto_fn) { return NRes::ret(); }

// ---- Array ----

// An array whose elements are all plain data in `elems`: what the native array methods work on directly.
static bool plain_array(StateImpl& I, Value v) {
  if (I.proto_indexed()) return false;  // a hole may read through to it
  if (v.t != T_OBJ || as_obj(v)->cls != C_ARRAY) return false;
  Array* a = static_cast<Array*>(as_obj(v));
  return !a->sparse && !a->frozen && !a->fixed_len && a->extensible;
}

// The same method written in JavaScript over `length` and indexed properties (the prelude's generics), for other receivers.
static NRes generic(State& S, const CallArgs& a, const char* name) {
  StateImpl& I = *S.I;
  Value f = I.get_data(I.generics, I.intern_ascii(name)), r;
  if (!I.call(f, a.this_val, a.argv, a.argc, r)) return NRes::err();
  return NRes::ret(r);
}

FN(array_ctor) {
  StateImpl& I = *S.I;
  Object* proto = proto_for(I, a, I.array_proto);
  TRY(proto);
  Array* r = I.new_array();
  r->proto = proto;
  if (a.argc == 1 && a.argv[0].t == T_NUM) {
    bool ok;
    TRY(I.set_array_length(r, a.argv[0], ok));
  } else {
    r->elems.assign(a.argv, a.argv + a.argc);
  }
  return NRes::ret(ov(r));
}

FN(array_isArray) {
  bool arr = false;
  TRY(S.I->is_array_deep(a[0], arr));
  return NRes::ret(Value::boolean(arr));
}

// SORT_PLAIN: sorts VALS (a dense array of the prelude's own) in place when nobody can observe how: numbers by
// `(a, b) => a - b` (or the reverse), or strings and numbers with no comparator. False: left as it was.
FN(sort_plain) {
  StateImpl& I = *S.I;
  std::vector<Value>& e = static_cast<Array*>(as_obj(a[0]))->elems;
  if (a[1].is_undefined()) {
    std::vector<std::pair<Str*, Value>> keyed;
    for (const Value& v : e)
      if (v.t != T_STR && v.t != T_NUM) return NRes::ret(Value::boolean(false));
    keyed.reserve(e.size());
    for (const Value& v : e) {
      Str* s;
      TRY(I.to_str(v, s));
      keyed.emplace_back(s, v);
    }
    std::stable_sort(keyed.begin(), keyed.end(), [](const std::pair<Str*, Value>& x, const std::pair<Str*, Value>& y) { return x.first->s.compare(y.first->s) < 0; });
    for (std::size_t i = 0; i < e.size(); i++) e[i] = keyed[i].second;
    return NRes::ret(Value::boolean(true));
  }
  Function* f = a[1].t == T_OBJ && as_obj(a[1])->cls == C_FUNCTION ? static_cast<Function*>(as_obj(a[1])) : nullptr;
  if (!f || (f->fkind != F_NORMAL && f->fkind != F_ARROW) || !f->code->plain || f->code->nparams != 2) return NRes::ret(Value::boolean(false));
  const std::vector<Ins>& c = f->code->code;
  if (c.size() < 4 || c[0].op != OP_GET_LOCAL2 || c[1].op != OP_GET_LOCAL || c[2].op != OP_SUB || c[3].op != OP_RETURN) return NRes::ret(Value::boolean(false));
  int x = c[0].a & 0xffff, y = c[0].a >> 16;
  if (x + y != 1) return NRes::ret(Value::boolean(false));
  for (const Value& v : e)
    if (v.t != T_NUM || v.n != v.n) return NRes::ret(Value::boolean(false));
  if (x == 0) std::stable_sort(e.begin(), e.end(), [](const Value& p, const Value& q) { return p.n < q.n; });
  else std::stable_sort(e.begin(), e.end(), [](const Value& p, const Value& q) { return p.n > q.n; });
  return NRes::ret(Value::boolean(true));
}

FN(array_push) {
  if (!plain_array(*S.I, a.this_val)) return generic(S, a, "push");
  Array* t = static_cast<Array*>(as_obj(a.this_val));
  t->elems.insert(t->elems.end(), a.argv, a.argv + a.argc);
  return NRes::ret(Value::number(static_cast<double>(t->elems.size())));
}

FN(array_pop) {
  if (!plain_array(*S.I, a.this_val)) return generic(S, a, "pop");
  Array* t = static_cast<Array*>(as_obj(a.this_val));
  if (t->elems.empty()) return NRes::ret();
  Value v = t->elems.back();
  t->elems.pop_back();
  return NRes::ret(v.is_uninit() ? Value() : v);
}

FN(array_shift) {
  if (!plain_array(*S.I, a.this_val)) return generic(S, a, "shift");
  Array* t = static_cast<Array*>(as_obj(a.this_val));
  if (t->elems.empty()) return NRes::ret();
  Value v = t->elems.front();
  t->elems.erase(t->elems.begin());
  return NRes::ret(v.is_uninit() ? Value() : v);
}

FN(array_unshift) {
  if (!plain_array(*S.I, a.this_val)) return generic(S, a, "unshift");
  Array* t = static_cast<Array*>(as_obj(a.this_val));
  t->elems.insert(t->elems.begin(), a.argv, a.argv + a.argc);
  return NRes::ret(Value::number(static_cast<double>(t->elems.size())));
}

// Whether ArraySpeciesCreate makes a plain array for A: nothing about its constructor was changed.
static bool plain_species(StateImpl& I, Object* a) {
  if (a->proto != I.array_proto) return false;
  for (Prop& p : a->props)
    if (p.key == I.a_constructor) return false;
  Prop* c = I.find_own(I.array_proto, I.a_constructor);
  return c && c->v.t == T_OBJ && c->v.p == I.array_fn;
}

// Whether converting an argument from the one at FIRST on may run code of the program, which may change the array: that is the
// generic method's, whose steps are the specification's.
static bool runs_code(const CallArgs& a, int first, int last) {
  for (int i = first; i <= last; i++)
    if (a[i].t == T_OBJ) return true;
  return false;
}

FN(array_slice) {
  StateImpl& I = *S.I;
  if (!plain_array(*S.I, a.this_val) || runs_code(a, 0, 1) || !plain_species(I, as_obj(a.this_val))) return generic(S, a, "slice");
  Array* t = static_cast<Array*>(as_obj(a.this_val));
  double len = static_cast<double>(t->elems.size()), b, e;
  TRY(rel_arg(I, a[0], len, 0, b));
  TRY(rel_arg(I, a[1], len, len, e));
  Array* r = I.new_array();
  if (b < e) r->elems.assign(t->elems.begin() + static_cast<std::size_t>(b), t->elems.begin() + static_cast<std::size_t>(e));
  return NRes::ret(ov(r));
}

FN(array_splice) {
  StateImpl& I = *S.I;
  if (!plain_array(*S.I, a.this_val) || runs_code(a, 0, 1) || !plain_species(I, as_obj(a.this_val))) return generic(S, a, "splice");
  Array* t = static_cast<Array*>(as_obj(a.this_val));
  double len = static_cast<double>(t->elems.size()), b, n;
  TRY(rel_arg(I, a[0], len, 0, b));
  if (a.argc == 0) {
    n = 0;
  } else if (a.argc == 1) {
    n = len - b;
  } else {
    TRY(I.to_integer(a[1], n));
    n = std::max(0.0, std::min(n, len - b));
  }
  Array* r = I.new_array();
  auto first = t->elems.begin() + static_cast<std::size_t>(b);
  r->elems.assign(first, first + static_cast<std::size_t>(n));
  t->elems.erase(first, first + static_cast<std::size_t>(n));
  if (a.argc > 2) t->elems.insert(t->elems.begin() + static_cast<std::size_t>(b), a.argv + 2, a.argv + a.argc);
  return NRes::ret(ov(r));
}

// Array.prototype.concat. The result is made here unless the receiver's species asks for another constructor (then
// the prelude's G.concat makes it); an item is spread when Symbol.isConcatSpreadable says so, else when it is an array.
FN(array_concat) {
  StateImpl& I = *S.I;
  Object* self;
  TRY(I.to_object(a.this_val, self));
  bool arr;
  TRY(I.is_array_deep(ov(self), arr));
  if (arr) {
    Value C;
    TRY(I.get(ov(self), I.a_constructor, C));
    if (I.foreign_array(C)) {
      C = Value();
    } else if (C.t == T_OBJ) {
      TRY(I.get(C, I.sym_species, C));
      if (C.t == T_NULL) C = Value();
    }
    if (!C.is_undefined() && !(C.t == T_OBJ && C.p == I.array_fn)) {
      std::vector<Value> args{C};
      args.insert(args.end(), a.argv, a.argv + a.argc);
      Value f = I.get_data(I.generics, I.intern_ascii("concat")), r;
      if (!I.call(f, ov(self), args.data(), static_cast<int>(args.size()), r)) return NRes::err();
      return NRes::ret(r);
    }
  }
  Array* r = I.new_array();
  auto add = [&](Value v) -> bool {
    bool spread = false;
    if (v.t == T_OBJ) {
      Value flag;
      if (!I.get(v, I.sym_isConcatSpreadable, flag)) return false;
      if (!flag.is_undefined()) spread = I.truthy(flag);
      else if (!I.is_array_deep(v, spread)) return false;
    }
    if (!spread) {
      r->elems.push_back(v);
      return true;
    }
    Object* o = as_obj(v);
    if (o->cls == C_ARRAY && !o->is_proxy && !static_cast<Array*>(o)->sparse && o->proto == I.array_proto && I.plain_protos()) {
      Array* src = static_cast<Array*>(o);
      r->elems.insert(r->elems.end(), src->elems.begin(), src->elems.end());
      return true;
    }
    Value lv;
    double len;
    if (!I.get(v, I.a_length, lv) || !I.to_integer(lv, len)) return false;
    if (len < 0) len = 0;
    if (len > 9007199254740991.0) len = 9007199254740991.0;
    if (static_cast<double>(r->elems.size()) + len > 9007199254740991.0) return I.throw_type("Array.prototype.concat: the result is too long");
    if (static_cast<double>(r->elems.size()) + len > static_cast<double>(kMaxElems)) return I.throw_error("RangeError", "Invalid array length");
    std::size_t base = r->elems.size();
    r->elems.resize(base + static_cast<std::size_t>(len), Value::uninit());
    for (std::uint32_t k = 0; k < static_cast<std::uint32_t>(len); k++) {
      int has = I.has_prop3(o, I.key_index(k));
      if (has < 0) return false;
      if (!has) continue;
      Value e;
      if (I.get_prop(v, I.key_index(k), e) < 0) return false;
      if (base + k < r->elems.size()) r->elems[base + k] = e;
    }
    return true;
  };
  TRY(add(ov(self)));
  for (int i = 0; i < a.argc; i++) TRY(add(a.argv[i]));
  return NRes::ret(ov(r));
}

FN(array_join) {
  StateImpl& I = *S.I;
  if (!plain_array(*S.I, a.this_val)) return generic(S, a, "join");
  Array* t = static_cast<Array*>(as_obj(a.this_val));
  std::u16string sep = u",", r;
  if (!a[0].is_undefined()) {
    Str* s;
    TRY(I.to_str(a[0], s));
    sep = s->s;
  }
  for (std::size_t i = 0; i < t->elems.size(); i++) {
    if (i) r += sep;
    Value v = t->elems[i];
    if (v.is_uninit() && !I.plain_protos()) TRY(I.get_prop(a.this_val, I.key_index(static_cast<std::uint32_t>(i)), v) >= 0);
    if (v.is_uninit() || v.is_nullish()) continue;
    std::uint32_t u;
    if (v.t == T_NUM && is_index_num(v.n, u)) {  // its digits, without a string of their own
      char16_t digits[10];
      int at = 10;
      do {
        digits[--at] = static_cast<char16_t>(u'0' + u % 10);
        u /= 10;
      } while (u);
      r.append(digits + at, static_cast<std::size_t>(10 - at));
      continue;
    }
    Str* s;
    TRY(I.to_str(v, s));
    r += s->s;
    if (r.size() > kMaxStr) return S.error("RangeError", "Invalid string length");
  }
  return NRes::ret(sv(I.new_str(std::move(r))));
}

FN(array_reverse) {
  if (!plain_array(*S.I, a.this_val)) return generic(S, a, "reverse");
  Array* t = static_cast<Array*>(as_obj(a.this_val));
  std::reverse(t->elems.begin(), t->elems.end());
  return NRes::ret(a.this_val);
}

// indexOf (0), lastIndexOf (1), includes (2).
FN(array_indexOf) {
  StateImpl& I = *S.I;
  int what = static_cast<int>(reinterpret_cast<std::intptr_t>(data));
  if (!plain_array(*S.I, a.this_val) || runs_code(a, 1, 1)) return generic(S, a, what == 0 ? "indexOf" : what == 1 ? "lastIndexOf" : "includes");
  Array* t = static_cast<Array*>(as_obj(a.this_val));
  double len = static_cast<double>(t->elems.size()), from;
  if (len == 0) return NRes::ret(what == 2 ? Value::boolean(false) : Value::number(-1));
  if (what == 1) {
    if (a.argc > 1) {
      TRY(I.to_integer(a[1], from));
      from = from < 0 ? len + from : std::min(from, len - 1);
    } else {
      from = len - 1;
    }
    for (double i = from; i >= 0; i--) {
      Value e = t->elems[static_cast<std::size_t>(i)];
      if (!e.is_uninit() && I.strict_equals(e, a[0])) return NRes::ret(Value::number(i + 0.0));
    }
    return NRes::ret(Value::number(-1));
  }
  TRY(rel_arg(I, a[1], len, 0, from));
  for (std::size_t i = static_cast<std::size_t>(from); i < t->elems.size(); i++) {
    Value e = t->elems[i];
    if (what == 2) {
      if (I.same_value_zero(e.is_uninit() ? Value() : e, a[0])) return NRes::ret(Value::boolean(true));
    } else if (!e.is_uninit() && I.strict_equals(e, a[0])) {
      return NRes::ret(Value::number(static_cast<double>(i)));
    }
  }
  return NRes::ret(what == 2 ? Value::boolean(false) : Value::number(-1));
}

FN(array_fill) {
  StateImpl& I = *S.I;
  if (!plain_array(*S.I, a.this_val) || runs_code(a, 1, 2)) return generic(S, a, "fill");
  Array* t = static_cast<Array*>(as_obj(a.this_val));
  double len = static_cast<double>(t->elems.size()), b, e;
  TRY(rel_arg(I, a[1], len, 0, b));
  TRY(rel_arg(I, a[2], len, len, e));
  for (double i = b; i < e; i++) t->elems[static_cast<std::size_t>(i)] = a[0];
  return NRes::ret(a.this_val);
}

FN(array_at) {
  StateImpl& I = *S.I;
  if (!plain_array(*S.I, a.this_val) || runs_code(a, 0, 0)) return generic(S, a, "at");
  Array* t = static_cast<Array*>(as_obj(a.this_val));
  double i;
  TRY(I.to_integer(a[0], i));
  if (i < 0) i += static_cast<double>(t->elems.size());
  if (i < 0 || i >= static_cast<double>(t->elems.size())) return NRes::ret();
  Value v = t->elems[static_cast<std::size_t>(i)];
  return NRes::ret(v.is_uninit() ? Value() : v);
}

FN(array_iter) {
  StateImpl& I = *S.I;
  Object* o;
  TRY(I.to_object(a.this_val, o));
  return NRes::ret(ov(I.new_iter(IT_ARRAY, static_cast<IterWhat>(reinterpret_cast<std::intptr_t>(data)), ov(o))));
}

// ---- iterators ----

FN(iter_next_fn) {
  StateImpl& I = *S.I;
  // data: which of the iterator prototypes this is the `next` of
  if (a.this_val.t != T_OBJ || as_obj(a.this_val)->cls != C_ITER || I.iter_proto_of(static_cast<IterObj*>(as_obj(a.this_val))) != data)
    return S.error("TypeError", "next called on an incompatible receiver " + I.inspect(a.this_val, 1));
  Value v;
  bool done;
  TRY(I.iter_step(static_cast<IterObj*>(as_obj(a.this_val)), v, done));
  Object* r = I.new_object();
  I.add_prop(r, I.a_value, v, P_ALL);
  I.add_prop(r, I.a_done, Value::boolean(done), P_ALL);
  return NRes::ret(ov(r));
}

FN(return_this) { return NRes::ret(a.this_val); }

// ---- errors ----

static NRes make_error(State& S, Object* proto, Value message, Value options) {
  StateImpl& I = *S.I;
  if (!proto) return NRes::err();
  Object* e = I.new_error(proto, nullptr);
  int pin = S.pin(ov(e));
  std::string header;
  bool ok = true;
  if (!message.is_undefined()) {
    Str* m;
    ok = I.to_str(message, m);
    if (ok) I.add_prop(e, I.a_message, sv(m), P_WRITABLE | P_CONFIG);
  }
  if (ok && options.t == T_OBJ) {
    int has = I.has_prop3(as_obj(options), I.key_atom(I.a_cause));
    Value c;
    ok = has >= 0 && (!has || I.get(options, I.a_cause, c));
    if (ok && has) I.add_prop(e, I.a_cause, c, P_WRITABLE | P_CONFIG);
  }
  Value name;
  ok = ok && I.get(ov(e), I.a_name, name);
  S.unpin(pin);
  TRY(ok);
  if (name.t == T_STR) header = utf16_to_utf8(as_str(name)->s);
  Value msg = I.get_data(e, I.a_message);
  if (msg.t == T_STR && !as_str(msg)->s.empty()) header += ": " + utf16_to_utf8(as_str(msg)->s);
  I.add_prop(e, I.sym_stack, str_of(I, header + I.stack_trace()), 0);
  return NRes::ret(ov(e));
}

FN(error_ctor) { return make_error(S, proto_for(*S.I, a, static_cast<Object*>(data)), a[0], a[1]); }
// The prelude's makeError(newTarget, prototype, message, options), for the error classes written there.
FN(make_error_fn) {
  CallArgs c = a;
  c.new_target = a[0];
  return make_error(S, proto_for(*S.I, c, as_obj(a[1])), a[2], a[3]);
}

NRes is_constructor_fn(State& S, const CallArgs& a, void*);  // nfcast_js_more.cpp

// ERROR_STACK: Error.prototype.stack's getter gives the trace of an error (kept under a private name, so that an
// error has no `stack` property of its own) and undefined for anything else; the prelude has the setter.
FN(error_stack_get) {
  StateImpl& I = *S.I;
  if (a.this_val.t != T_OBJ) return S.error("TypeError", "Error.prototype.stack getter called on a non-object");
  Object* o = as_obj(a.this_val);
  if (o->is_proxy || o->cls != C_ERROR) return NRes::ret(Value());
  Prop* p = I.find_own(o, I.sym_stack);
  return NRes::ret(p ? p->v : sv(I.a_empty));
}

FN(error_isError) { return NRes::ret(Value::boolean(a[0].t == T_OBJ && as_obj(a[0])->cls == C_ERROR)); }

FN(error_toString) {
  StateImpl& I = *S.I;
  if (a.this_val.t != T_OBJ) return S.error("TypeError", "Error.prototype.toString called on a non-object");
  Value name, msg;
  Str *n = nullptr, *m = I.a_empty;
  TRY(I.get(a.this_val, I.a_name, name));
  TRY(I.get(a.this_val, I.a_message, msg));
  if (name.is_undefined()) n = I.intern_ascii("Error");
  else TRY(I.to_str(name, n));
  if (!msg.is_undefined()) TRY(I.to_str(msg, m));
  if (n->s.empty()) return NRes::ret(sv(m));
  if (m->s.empty()) return NRes::ret(sv(n));
  return NRes::ret(sv(I.new_str(n->s + u": " + m->s)));
}

// ---- Map and Set ----

static Value map_key(Value k) { return k.t == T_NUM && k.n == 0 ? Value::number(0) : k; }

static int map_find(StateImpl& I, MapObj* m, Value k) {
  auto range = m->index.equal_range(hash_value(k));
  for (auto it = range.first; it != range.second; ++it)
    if (I.same_value_zero(m->entries[it->second].k, k)) return static_cast<int>(it->second);
  return -1;
}

static void map_put(StateImpl& I, MapObj* m, Value k, Value v) {
  k = map_key(k);
  int at = map_find(I, m, k);
  if (at >= 0) {
    m->entries[at].v = v;
    return;
  }
  m->index.emplace(hash_value(k), static_cast<std::uint32_t>(m->entries.size()));
  m->entries.push_back(MapObj::Entry{k, v});
  m->live++;
}

static MapObj* map_this(StateImpl& I, const CallArgs& a, Class c) {
  if (a.this_val.t == T_OBJ && as_obj(a.this_val)->cls == c) return static_cast<MapObj*>(as_obj(a.this_val));
  I.throw_type("Method %s.prototype called on incompatible receiver %s", c == C_MAP ? "Map" : "Set", I.inspect(a.this_val, 1).c_str());
  return nullptr;
}

FN(map_set);
FN(set_add);

// Map (data null) and Set (data non-null).
FN(map_ctor) {
  StateImpl& I = *S.I;
  bool is_set = data != nullptr;
  if (!a.is_construct()) return S.error("TypeError", is_set ? "Constructor Set requires 'new'" : "Constructor Map requires 'new'");
  MapObj* m = new MapObj;
  m->cls = is_set ? C_SET : C_MAP;
  m->proto = proto_for(I, a, is_set ? I.set_proto : I.map_proto);
  TRY(!I.has_exc);
  I.link(m, G_OBJ);
  if (!a[0].is_nullish()) {
    int pin = S.pin(ov(m));
    Value adder;
    bool ok = I.get(ov(m), I.intern_ascii(is_set ? "add" : "set"), adder);
    if (ok && !I.is_callable(adder)) ok = I.throw_type("'%s' is not a function", is_set ? "add" : "set");
    bool plain = ok && as_obj(adder)->cls == C_FUNCTION && static_cast<Function*>(as_obj(adder))->fkind == F_NATIVE &&
                 static_cast<Function*>(as_obj(adder))->native == (is_set ? set_add : map_set);
    IterObj* it = nullptr;
    ok = ok && I.iter_open(a[0], it);
    int pin_it = ok ? S.pin(ov(it)) : 0;
    while (ok) {
      Value item, k, v, r;
      bool done;
      if (!(ok = I.iter_next(it, item, done)) || done) break;
      if (is_set) k = item;
      else ok = item.t == T_OBJ ? I.get_prop(item, I.key_index(0), k) >= 0 && I.get_prop(item, I.key_index(1), v) >= 0
                                : I.throw_type("Iterator value %s is not an entry object", I.inspect(item, 1).c_str());
      if (ok && plain) {
        map_put(I, m, k, v);
      } else if (ok) {
        Value args[2] = {k, v};
        ok = I.call(adder, ov(m), args, is_set ? 1 : 2, r);
      }
      if (!ok) I.iter_close(ov(it), true);
    }
    if (it) S.unpin(pin_it);
    S.unpin(pin);
    TRY(ok);
  }
  return NRes::ret(ov(m));
}

#define MAP_THIS(c)                 \
  StateImpl& I = *S.I;              \
  MapObj* m = map_this(I, a, c);    \
  TRY(m)

FN(map_get) {
  MAP_THIS(C_MAP);
  int at = map_find(I, m, map_key(a[0]));
  return NRes::ret(at >= 0 ? m->entries[at].v : Value());
}

FN(map_set) {
  MAP_THIS(C_MAP);
  map_put(I, m, a[0], a[1]);
  return NRes::ret(a.this_val);
}

FN(set_add) {
  MAP_THIS(C_SET);
  map_put(I, m, a[0], Value());
  return NRes::ret(a.this_val);
}

FN(map_has) {
  MAP_THIS(data ? C_SET : C_MAP);
  return NRes::ret(Value::boolean(map_find(I, m, map_key(a[0])) >= 0));
}

FN(map_delete) {
  MAP_THIS(data ? C_SET : C_MAP);
  Value k = map_key(a[0]);
  int at = map_find(I, m, k);
  if (at < 0) return NRes::ret(Value::boolean(false));
  auto range = m->index.equal_range(hash_value(k));
  for (auto it = range.first; it != range.second; ++it)
    if (static_cast<int>(it->second) == at) {
      m->index.erase(it);
      break;
    }
  m->entries[at].k = Value::uninit();  // iterators in flight skip it
  m->entries[at].v = Value();
  m->live--;
  return NRes::ret(Value::boolean(true));
}

FN(map_clear) {
  MAP_THIS(data ? C_SET : C_MAP);
  for (auto& e : m->entries) {
    e.k = Value::uninit();
    e.v = Value();
  }
  m->index.clear();
  m->live = 0;
  return NRes::ret();
}

FN(map_size) {
  MAP_THIS(data ? C_SET : C_MAP);
  return NRes::ret(Value::number(static_cast<double>(m->live)));
}

// data: the IterWhat, plus 8 for a Set.
FN(map_iter) {
  std::intptr_t d = reinterpret_cast<std::intptr_t>(data);
  MAP_THIS(d & 8 ? C_SET : C_MAP);
  return NRes::ret(ov(I.new_iter(IT_MAP, static_cast<IterWhat>(d & 7), a.this_val)));
}

// ---- globals ----

FN(console_log) {
  StateImpl& I = *S.I;
  std::string line;
  for (int i = 0; i < a.argc; i++) {
    if (i) line += " ";
    line += I.inspect(a.argv[i], 0);
  }
  line += "\n";
  (data ? S.err : S.out)(line);
  return NRes::ret();
}

FN(symbol_ctor) {
  StateImpl& I = *S.I;
  if (a.is_construct()) return S.error("TypeError", "Symbol is not a constructor");
  Str* d = nullptr;
  if (!a[0].is_undefined()) TRY(I.to_str(a[0], d));
  return NRes::ret(mk(T_SYM, I.new_symbol(d)));
}

// An async generator's next (0), throw (1), return (2): the request is queued and its promise returned.
FN(agen_method) {
  StateImpl& I = *S.I;
  Value cap;
  TRY(I.call(I.get_data(I.generics, I.intern_ascii("promiseCap")), Value(), nullptr, 0, cap));
  Array* c = static_cast<Array*>(as_obj(cap));
  if (a.this_val.t != T_OBJ || as_obj(a.this_val)->cls != C_GENERATOR || !static_cast<GenObj*>(as_obj(a.this_val))->agen) {
    I.throw_type("AsyncGenerator method called on incompatible receiver %s", I.inspect(a.this_val, 1).c_str());
    Value e = I.exc, ignored;
    I.has_exc = false;
    TRY(I.call(c->elems[2], Value(), &e, 1, ignored));
    return NRes::ret(c->elems[0]);
  }
  GenObj* g = static_cast<GenObj*>(as_obj(a.this_val));
  g->queue.push_back(GenObj::Request{static_cast<int>(reinterpret_cast<std::intptr_t>(data)), a[0], c->elems[1], c->elems[2]});
  TRY(I.agen_drain(g));
  return NRes::ret(c->elems[0]);
}

// The prelude's `enqueue(function)`: a promise job.
FN(prelude_enqueue) {
  S.I->jobs.push_back(a[0]);
  return NRes::ret();
}

// The prelude's `def(object, name, function)`: a writable, configurable, non-enumerable method.
FN(prelude_def) {
  StateImpl& I = *S.I;
  Key k;
  TRY(I.to_key(a[1], k));
  if (I.is_callable(a[2])) {
    Function* f = static_cast<Function*>(as_obj(a[2]));
    if (f->fkind == F_NORMAL && !f->materialized) f->fkind = F_METHOD;
    // a function defined under a symbol, or written without a name, is named after its key (a fourth argument: an
    // alias, which keeps the name it has)
    if (!f->materialized && f->fkind != F_NATIVE && !k.is_index && !I.truthy(a[3]) && (k.atom->gk == G_SYM || !f->name || f->name->s.empty())) f->name = I.key_name(k, nullptr);
  }
  TRY(I.define_own(as_obj(a[0]), k, a[2], P_WRITABLE | P_CONFIG));
  return NRes::ret();
}

// Built-ins that call back into JavaScript are written in JavaScript: their callbacks are ordinary frames, not nested runs.
static const char kPrelude[] = R"JS((function (def, G, enqueue, Object, Array, String, Number, Boolean, Symbol, Math, JSON, Reflect, Map, Set, RegExp, Date, Function, Error, TypeError, RangeError, SyntaxError) {
  'use strict';
  // The globals as they are now: a program may replace them.
  var Object = globalThis.Object, Array = globalThis.Array, String = globalThis.String, Number = globalThis.Number, Math = globalThis.Math, Symbol = globalThis.Symbol,
      Reflect = globalThis.Reflect, Map = globalThis.Map, Set = globalThis.Set, JSON = globalThis.JSON, Error = globalThis.Error, TypeError = globalThis.TypeError,
      RangeError = globalThis.RangeError, SyntaxError = globalThis.SyntaxError, ReferenceError = globalThis.ReferenceError, RegExp = globalThis.RegExp;
  var AP = Array.prototype, nativeSlice = AP.slice;
  function toObj(x) { if (x === undefined || x === null) throw new TypeError('Array.prototype method called on null or undefined'); return Object(x); }
  function toLen(x) { x = Math.trunc(+x); return x > 0 ? (x < 9007199254740991 ? x : 9007199254740991) : 0; }
  function rel(x, n, d) { if (x === undefined) return d; x = Math.trunc(+x) || 0; return x < 0 ? (n + x > 0 ? n + x : 0) : (x < n ? x : n); }
  // The array methods over `length` and indexed properties, for receivers the native ones do not take (array-likes,
  // arrays with accessor elements or frozen ones).
  G.push = function () {
    var o = toObj(this), n = toLen(o.length);
    if (n + arguments.length > 9007199254740991) throw new TypeError('Pushing ' + arguments.length + ' elements on an array-like of length ' + n + ' is disallowed');
    for (var i = 0; i < arguments.length; i++) o[n++] = arguments[i];
    o.length = n;
    return n;
  };
  G.pop = function () {
    var o = toObj(this), n = toLen(o.length);
    if (n === 0) { o.length = 0; return undefined; }
    var v = o[n - 1];
    delete o[n - 1];
    o.length = n - 1;
    return v;
  };
  G.shift = function () {
    var o = toObj(this), n = toLen(o.length);
    if (n === 0) { o.length = 0; return undefined; }
    var v = o[0];
    for (var i = 1; i < n; i++) { if (i in o) o[i - 1] = o[i]; else delete o[i - 1]; }
    delete o[n - 1];
    o.length = n - 1;
    return v;
  };
  G.unshift = function () {
    var o = toObj(this), n = toLen(o.length), c = arguments.length;
    if (c > 0) {
      if (n + c > 9007199254740991) throw new TypeError('Invalid array length');
      for (var i = n; i > 0; i--) { if ((i - 1) in o) o[i + c - 1] = o[i - 1]; else delete o[i + c - 1]; }
      for (var j = 0; j < c; j++) o[j] = arguments[j];
    }
    o.length = n + c;
    return n + c;
  };
  G.reverse = function () {
    var o = toObj(this), n = toLen(o.length);
    for (var lo = 0, hi = n - 1; lo < hi; lo++, hi--) {
      var hasLo = lo in o, a = hasLo ? o[lo] : undefined, hasHi = hi in o, b = hasHi ? o[hi] : undefined;
      if (hasHi) o[lo] = b; else if (hasLo) delete o[lo];
      if (hasLo) o[hi] = a; else if (hasHi) delete o[hi];
    }
    return o;
  };
  G.indexOf = function (x, from) {
    var o = toObj(this), n = toLen(o.length);
    if (n === 0) return -1;
    for (var i = rel(from, n, 0); i < n; i++) if (i in o && o[i] === x) return i;
    return -1;
  };
  G.lastIndexOf = function (x, from) {
    var o = toObj(this), n = toLen(o.length);
    if (n === 0) return -1;
    var i = arguments.length > 1 ? Math.trunc(+from) || 0 : n - 1;
    i = i < 0 ? n + i : (i < n - 1 ? i : n - 1);
    for (; i >= 0; i--) if (i in o && o[i] === x) return i;
    return -1;
  };
  G.includes = function (x, from) {
    var o = toObj(this), n = toLen(o.length);
    if (n === 0) return false;
    for (var i = rel(from, n, 0); i < n; i++) { var v = o[i]; if (v === x || (v !== v && x !== x)) return true; }
    return false;
  };
  G.join = function (sep) {
    var o = toObj(this), n = toLen(o.length), r = '';
    sep = sep === undefined ? ',' : String(sep);
    for (var i = 0; i < n; i++) { var v = o[i]; if (i) r += sep; if (v !== undefined && v !== null) r += String(v); }
    return r;
  };
  G.fill = function (v, start, end) {
    var o = toObj(this), n = toLen(o.length), e = rel(end, n, n);
    for (var i = rel(start, n, 0); i < e; i++) o[i] = v;
    return o;
  };
  G.at = function (i) {
    var o = toObj(this), n = toLen(o.length);
    i = Math.trunc(+i) || 0;
    if (i < 0) i += n;
    return i < 0 || i >= n ? undefined : o[i];
  };
  G.slice = function (start, end) {
    var o = toObj(this), n = toLen(o.length), k = rel(start, n, 0), fin = rel(end, n, n), count = Math.max(fin - k, 0), C = arraySpecies(o), i = 0;
    if (C === undefined && count > 4294967295) throw new RangeError('Invalid array length');
    var A = C === undefined ? [] : new C(count);
    for (; k < fin; k++, i++) if (k in o) createData(A, i, o[k]);
    A.length = i;
    return A;
  };
  G.splice = function (start, count) {
    var o = toObj(this), n = toLen(o.length), s = rel(start, n, 0), items = arguments.length > 2 ? arguments.length - 2 : 0, i;
    var del = arguments.length === 0 ? 0 : arguments.length === 1 ? n - s : Math.min(Math.max(Math.trunc(+count) || 0, 0), n - s);
    if (n + items - del > 9007199254740991) throw new TypeError('Invalid array length');
    var C = arraySpecies(o), removed = C === undefined ? new ArrayCtor(del) : new C(del);
    for (i = 0; i < del; i++) if ((s + i) in o) createData(removed, i, o[s + i]);
    removed.length = del;
    if (items < del) {
      for (i = s; i < n - del; i++) { if ((i + del) in o) o[i + items] = o[i + del]; else delete o[i + items]; }
      for (i = n; i > n - del + items; i--) delete o[i - 1];
    } else if (items > del) {
      for (i = n - del; i > s; i--) { if ((i + del - 1) in o) o[i + items - 1] = o[i + del - 1]; else delete o[i + items - 1]; }
    }
    for (i = 0; i < items; i++) o[s + i] = arguments[i + 2];
    o.length = n - del + items;
    return removed;
  };
  def(AP, 'copyWithin', function copyWithin(target, start, end = undefined) {
    var o = toObj(this), n = toLen(o.length), to = rel(target, n, 0), from = rel(start, n, 0), fin = rel(end, n, n);
    var count = Math.min(fin - from, n - to), dir = 1;
    if (from < to && to < from + count) { dir = -1; from += count - 1; to += count - 1; }
    for (; count > 0; count--, from += dir, to += dir) { if (from in o) o[to] = o[from]; else delete o[to]; }
    return o;
  });
  function denseCopy(x) {  // a plain array, whatever the species of X, with undefined for its holes
    var o = toObj(x), n = toLen(o.length);
    if (n > 4294967295) throw new RangeError('Invalid array length');
    var r = [];
    for (var i = 0; i < n; i++) r.push(o[i]);  // push defines: no setter up the chain is asked
    return r;
  }
  def(AP, 'toReversed', function toReversed() {
    var o = toObj(this), n = toLen(o.length), r = [];
    if (n > 4294967295) throw new RangeError('Invalid array length');
    for (var i = n - 1; i >= 0; i--) r.push(o[i]);
    return r;
  });
  def(AP, 'toLocaleString', function toLocaleString() {
    var o = toObj(this), n = toLen(o.length), r = '';
    for (var i = 0; i < n; i++) { if (i) r += ','; var v = o[i]; if (v !== undefined && v !== null) r += `${v.toLocaleString()}`; }
    return r;
  });
  var objToString = Object.prototype.toString;
  def(AP, 'toString', function toString() { var o = toObj(this), j = o.join; return typeof j === 'function' ? j.call(o) : objToString.call(o); });
  def(Object.prototype, 'toLocaleString', function toLocaleString() { return this.toString(); });
  def(AP, 'toSorted', function toSorted(cmp) { if (cmp !== undefined) callable(cmp); var r = denseCopy(this); return r.sort(cmp); });
  def(AP, 'toSpliced', function toSpliced(start, skipCount, ...items) {
    var o = toObj(this), n = toLen(o.length), s = rel(start, n, 0), i, r = [];
    var skip = arguments.length === 0 ? 0 : arguments.length === 1 ? n - s : Math.min(Math.max(Math.trunc(+skipCount) || 0, 0), n - s);
    if (n + items.length - skip > 9007199254740991) throw new TypeError('Invalid array length');
    if (n + items.length - skip > 4294967295) throw new RangeError('Invalid array length');
    for (i = 0; i < s; i++) r.push(o[i]);
    for (i = 0; i < items.length; i++) r.push(items[i]);
    for (i = s + skip; i < n; i++) r.push(o[i]);
    return r;
  });
  def(Array, 'of', function of(...items) {
    var C = this, n = items.length;
    if (typeof C !== 'function' || C === ArrayCtor || !G.isConstructor(C)) return items;
    var A = new C(n);
    for (var i = 0; i < n; i++) createData(A, i, items[i]);
    A.length = n;
    return A;
  });
  def(AP, 'with', function (index, value) {
    var o = toObj(this), n = toLen(o.length), i = Math.trunc(+index) || 0;
    if (i < 0) i += n;
    if (i < 0 || i >= n) throw new RangeError('Invalid index : ' + index);
    if (n > 4294967295) throw new RangeError('Invalid array length');
    var r = [];
    for (var k = 0; k < n; k++) r.push(k === i ? value : o[k]);
    return r;
  });
  def(Object, 'groupBy', function groupBy(items, f) {
    callable(f);
    var r = Object.create(null), i = 0;
    for (var v of items) { var k = f(v, i++); if (typeof k !== 'symbol') k = String(k); if (!(k in r)) r[k] = []; r[k].push(v); }
    return r;
  });
  function callable(f) { if (typeof f !== 'function') throw new TypeError(String(f) + ' is not a function'); }
  var ArrayCtor = Array, isArr = Array.isArray;
  // ArraySpeciesCreate's constructor for a result made from O; undefined: a plain array.
  function arraySpecies(o) {
    if (!isArr(o)) return undefined;
    var C = o.constructor;
    if (isObj(C)) { if (C !== ArrayCtor && G.foreignArray(C)) return undefined; C = C[Symbol.species]; if (C === null) C = undefined; }
    if (C === undefined || C === ArrayCtor) return undefined;
    if (typeof C !== 'function' || !G.isConstructor(C)) throw new TypeError('object.constructor[Symbol.species] is not a constructor');
    return C;
  }
  function createData(o, k, v) { if (!Reflect.defineProperty(o, k, { value: v, writable: true, enumerable: true, configurable: true })) throw new TypeError('Cannot add property ' + String(k) + ', object is not extensible'); }
  // The length is read (once) before the callback is checked, as the specification orders them.
  // concat for a receiver whose species is C (the native one makes plain results).
  G.concat = function (C) {
    if (typeof C !== 'function' || !G.isConstructor(C)) throw new TypeError('object.constructor[Symbol.species] is not a constructor');
    var o = this, A = new C(0), n = 0;
    for (var a = 0; a < arguments.length; a++) {
      var item = a === 0 ? o : arguments[a], spread = false;
      if (isObj(item)) { var flag = item[Symbol.isConcatSpreadable]; spread = flag !== undefined ? !!flag : isArr(item); }
      if (spread) {
        var len = toLen(item.length);
        if (n + len > 9007199254740991) throw new TypeError('Array.prototype.concat: the result is too long');
        for (var k = 0; k < len; k++, n++) if (k in item) createData(A, n, item[k]);
      } else {
        if (n >= 9007199254740991) throw new TypeError('Array.prototype.concat: the result is too long');
        createData(A, n++, item);
      }
    }
    A.length = n;
    return A;
  };
  def(AP, 'forEach', function forEach(f, t = undefined) {
    var o = toObj(this), n = toLen(o.length);
    callable(f);
    for (var i = 0; i < n; i++) if (i in o) f.call(t, o[i], i, o);
  });
  def(AP, 'map', function map(f, t = undefined) {
    var o = toObj(this), n = toLen(o.length);
    callable(f);
    var C = arraySpecies(o), i = 0, r;
    if (C === undefined) {
      r = new ArrayCtor(n);
      for (; i < n; i++) if (i in o) {
        var v = f.call(t, o[i], i, o);
        if (G.protoIndexed()) createData(r, i, v); else r[i] = v;  // asked each time: the callback may have made it so
      }
    } else {
      r = new C(n);
      for (; i < n; i++) if (i in o) createData(r, i, f.call(t, o[i], i, o));
    }
    return r;
  });
  def(AP, 'filter', function filter(f, t = undefined) {
    var o = toObj(this), n = toLen(o.length);
    callable(f);
    var C = arraySpecies(o), r = C === undefined ? [] : new C(0), k = 0;
    for (var i = 0; i < n; i++) if (i in o) {
      var v = o[i];
      if (f.call(t, v, i, o)) { if (C === undefined) r.push(v); else createData(r, k++, v); }  // push defines: no setter up the chain is asked
    }
    return r;
  });
  def(AP, 'some', function some(f, t = undefined) {
    var o = toObj(this), n = toLen(o.length);
    callable(f);
    for (var i = 0; i < n; i++) if (i in o && f.call(t, o[i], i, o)) return true;
    return false;
  });
  def(AP, 'every', function every(f, t = undefined) {
    var o = toObj(this), n = toLen(o.length);
    callable(f);
    for (var i = 0; i < n; i++) if (i in o && !f.call(t, o[i], i, o)) return false;
    return true;
  });
  def(AP, 'find', function find(f, t = undefined) {
    var o = toObj(this), n = toLen(o.length);
    callable(f);
    for (var i = 0; i < n; i++) { var v = o[i]; if (f.call(t, v, i, o)) return v; }
  });
  def(AP, 'findIndex', function findIndex(f, t = undefined) {
    var o = toObj(this), n = toLen(o.length);
    callable(f);
    for (var i = 0; i < n; i++) if (f.call(t, o[i], i, o)) return i;
    return -1;
  });
  def(AP, 'findLast', function findLast(f, t = undefined) {
    var o = toObj(this), n = toLen(o.length);
    callable(f);
    for (var i = n - 1; i >= 0; i--) { var v = o[i]; if (f.call(t, v, i, o)) return v; }
  });
  def(AP, 'findLastIndex', function findLastIndex(f, t = undefined) {
    var o = toObj(this), n = toLen(o.length);
    callable(f);
    for (var i = n - 1; i >= 0; i--) if (f.call(t, o[i], i, o)) return i;
    return -1;
  });
  def(AP, 'reduce', function reduce(f, init = undefined) {
    var o = toObj(this), n = toLen(o.length);
    callable(f);
    var i = 0, acc;
    if (arguments.length > 1) acc = init;
    else {
      while (i < n && !(i in o)) i++;
      if (i >= n) throw new TypeError('Reduce of empty array with no initial value');
      acc = o[i++];
    }
    for (; i < n; i++) if (i in o) acc = f(acc, o[i], i, o);
    return acc;
  });
  def(AP, 'reduceRight', function reduceRight(f, init = undefined) {
    var o = toObj(this), n = toLen(o.length);
    callable(f);
    var i = n - 1, acc;
    if (arguments.length > 1) acc = init;
    else {
      while (i >= 0 && !(i in o)) i--;
      if (i < 0) throw new TypeError('Reduce of empty array with no initial value');
      acc = o[i--];
    }
    for (; i >= 0; i--) if (i in o) acc = f(acc, o[i], i, o);
    return acc;
  });
  // FlattenIntoArray: PLAIN when A is a new array, which nothing but push has touched.
  function flatten(A, plain, o, n, at, depth, f, t) {
    for (var i = 0; i < n; i++) {
      if (!(i in o)) continue;
      var v = o[i];
      if (f !== undefined) v = f.call(t, v, i, o);
      if (depth > 0 && isArr(v)) at = flatten(A, plain, v, toLen(v.length), at, depth - 1);
      else if (plain) { A.push(v); at++; }
      else createData(A, at++, v);
    }
    return at;
  }
  def(AP, 'flat', function flat(depth = undefined) {
    var o = toObj(this), n = toLen(o.length), d = depth === undefined ? 1 : Math.trunc(+depth) || 0, C = arraySpecies(o), A = C === undefined ? [] : new C(0);
    flatten(A, C === undefined, o, n, 0, d);
    return A;
  });
  def(AP, 'flatMap', function flatMap(f, t = undefined) {
    var o = toObj(this), n = toLen(o.length);
    callable(f);
    var C = arraySpecies(o), A = C === undefined ? [] : new C(0);
    flatten(A, C === undefined, o, n, 0, 1, f, t);
    return A;
  });
  function byString(x, y) {
    x = String(x); y = String(y);
    return x < y ? -1 : x > y ? 1 : 0;
  }
  // A stable bottom-up merge sort.
  function msort(a, cmp) {
    var n = a.length;
    if (n < 2) return a;
    var b = nativeSlice.call(a);
    for (var w = 1; w < n; w *= 2) {
      for (var lo = 0; lo < n; lo += 2 * w) {
        var mid = lo + w < n ? lo + w : n, hi = lo + 2 * w < n ? lo + 2 * w : n, i = lo, j = mid, k = lo;
        while (i < mid && j < hi) b[k++] = cmp(a[j], a[i]) < 0 ? a[j++] : a[i++];
        while (i < mid) b[k++] = a[i++];
        while (j < hi) b[k++] = a[j++];
      }
      var t = a; a = b; b = t;
    }
    return a;
  }
  def(AP, 'sort', function sort(cmp) {
    if (cmp !== undefined) callable(cmp);
    var o = toObj(this);
    var vals = [], undef = 0, n = toLen(o.length), i;
    if (n < 2) return o;
    for (i = 0; i < n; i++) {
      if (!(i in o)) continue;
      var v = o[i];
      if (v === undefined) undef++; else vals.push(v);
    }
    if (!G.sortPlain(vals, cmp)) vals = msort(vals, cmp || byString);
    for (i = 0; i < vals.length; i++) o[i] = vals[i];
    for (; undef > 0; undef--) o[i++] = undefined;
    for (; i < n; i++) delete o[i];
    return o;
  });
  var arrayValues = AP.values;
  var stringValues = String.prototype[Symbol.iterator];
  def(Array, 'from', function from(items, mapfn = undefined, thisArg = undefined) {
    var C = this, mapping = mapfn !== undefined;
    if (mapping) callable(mapfn);
    if (items === undefined || items === null) throw new TypeError(String(items) + ' is not iterable');
    var method = items[Symbol.iterator], plain = typeof C !== 'function' || C === ArrayCtor || !G.isConstructor(C), A, k = 0, v;
    if (method !== undefined && method !== null) {
      callable(method);
      if (plain && ((typeof items === 'string' && method === stringValues) || (G.rawArray(items) && method === arrayValues))) {  // nothing to observe: walked natively
        if (!mapping) return [...items];
        A = [];
        if (typeof items === 'string') items = [...items];
        for (; k < items.length; k++) A.push(mapfn.call(thisArg, items[k], k));  // the array may change under it
        return A;
      }
      A = plain ? [] : new C();
      var it = method.call(items);
      if (!isObj(it)) throw new TypeError('Result of the Symbol.iterator method is not an object');
      var next = it.next;
      for (;;) {
        var r = next.call(it);
        if (!isObj(r)) throw new TypeError('Iterator result ' + String(r) + ' is not an object');
        if (r.done) { A.length = k; return A; }
        v = r.value;
        try {
          if (mapping) v = mapfn.call(thisArg, v, k);
          if (plain) A[k] = v; else createData(A, k, v);
        } catch (e) {
          try { var ret = it.return; if (ret !== undefined && ret !== null) ret.call(it); } catch (ignored) {}
          throw e;
        }
        k++;
      }
    }
    var like = Object(items), n = toLen(like.length);
    A = plain ? new ArrayCtor(n) : new C(n);
    for (; k < n; k++) {
      v = like[k];
      if (mapping) v = mapfn.call(thisArg, v, k);
      if (plain) A[k] = v; else createData(A, k, v);
    }
    A.length = n;
    return A;
  });
  var mapEntries = Map.prototype.entries, setValues = Set.prototype.values;
  def(Map.prototype, 'forEach', function forEach(f, t = undefined) {
    var it = mapEntries.call(this);
    callable(f);
    for (var e of it) f.call(t, e[1], e[0], this);
  });
  def(Set.prototype, 'forEach', function forEach(f, t = undefined) {
    var it = setValues.call(this);
    callable(f);
    for (var v of it) f.call(t, v, v, this);
  });
  // Annex B: the HTML methods of String.prototype.
  [['anchor', 'a', 'name'], ['big', 'big'], ['blink', 'blink'], ['bold', 'b'], ['fixed', 'tt'], ['fontcolor', 'font', 'color'], ['fontsize', 'font', 'size'],
   ['italics', 'i'], ['link', 'a', 'href'], ['small', 'small'], ['strike', 'strike'], ['sub', 'sub'], ['sup', 'sup']].map(function (m) {
    var tag = m[1], attr = m[2];
    var f = attr ? { [m[0]](value) {
      if (this === undefined || this === null) throw new TypeError('String.prototype.' + m[0] + ' called on null or undefined');
      return '<' + tag + ' ' + attr + '="' + String(value).split('"').join('&quot;') + '">' + String(this) + '</' + tag + '>';
    } } : { [m[0]]() {
      if (this === undefined || this === null) throw new TypeError('String.prototype.' + m[0] + ' called on null or undefined');
      return '<' + tag + '>' + String(this) + '</' + tag + '>';
    } };
    def(String.prototype, m[0], f[m[0]]);
  });
  function errorClass(C, name) {  // a built-in subclass of Error, callable without `new`
    Object.setPrototypeOf(C, Error);
    Object.defineProperty(C, 'prototype', { value: Object.create(Error.prototype), writable: false, enumerable: false });
    def(C.prototype, 'constructor', C);
    def(C.prototype, 'name', name);
    def(C.prototype, 'message', '');
    def(globalThis, name, C);
  }
  function AggregateError(errors, message, options = undefined) {
    var e = G.makeError(new.target, AggregateError.prototype, message, options);
    def(e, 'errors', [...errors]);
    return e;
  }
  errorClass(AggregateError, 'AggregateError');
  function isObj(x) { return (typeof x === 'object' && x !== null) || typeof x === 'function'; }
  function species(o, D) {
    var C = o.constructor;
    if (C === undefined) return D;
    if (!isObj(C)) throw new TypeError('The constructor property is not an object');
    var S = C[Symbol.species];
    return S === undefined || S === null ? D : S;
  }
  class Promise {
    #state = 0;  // 0 pending, 1 fulfilled, 2 rejected
    #value = undefined;
    #reactions = [];
    constructor(executor) {
      if (typeof executor !== 'function') throw new TypeError('Promise resolver ' + String(executor) + ' is not a function');
      var fns = Promise.#resolvers(this);
      try { executor(fns[0], fns[1]); } catch (e) { fns[1](e); }
    }
    static #resolvers(p) {
      var done = false;
      return [((v) => { if (done) return; done = true; Promise.#resolve(p, v); }),
              ((r) => { if (done) return; done = true; Promise.#settle(p, 2, r); })];
    }
    static #resolve(p, v) {
      if (v === p) return Promise.#settle(p, 2, new TypeError('Chaining cycle detected for promise'));
      if (!isObj(v)) return Promise.#settle(p, 1, v);
      var then;
      try { then = v.then; } catch (e) { return Promise.#settle(p, 2, e); }
      if (typeof then !== 'function') return Promise.#settle(p, 1, v);
      enqueue(function () {
        var fns = Promise.#resolvers(p);
        try { then.call(v, fns[0], fns[1]); } catch (e) { fns[1](e); }
      });
    }
    static #settle(p, state, value) {
      var rs = p.#reactions;
      p.#state = state;
      p.#value = value;
      p.#reactions = undefined;
      for (var i = 0; i < rs.length; i++) Promise.#schedule(rs[i], state, value);
    }
    static #schedule(r, state, value) {
      enqueue(function () {
        var h = state === 1 ? r.onF : r.onR, res;
        if (typeof h !== 'function') {
          if (r.cap) (state === 1 ? (0, r.cap.resolve) : (0, r.cap.reject))(value);
          return;
        }
        try { res = h(value); } catch (e) { if (r.cap) (0, r.cap.reject)(e); return; }
        if (r.cap) (0, r.cap.resolve)(res);
      });
    }
    static #cap(C) {
      if (typeof C !== 'function') throw new TypeError(String(C) + ' is not a constructor');
      var cap = { promise: undefined, resolve: undefined, reject: undefined };
      cap.promise = new C((res, rej) => {
        if (cap.resolve !== undefined || cap.reject !== undefined) throw new TypeError('Promise executor has already been invoked with non-undefined arguments');
        cap.resolve = res;
        cap.reject = rej;
      });
      if (typeof cap.resolve !== 'function' || typeof cap.reject !== 'function') throw new TypeError('Promise resolve or reject function is not callable');
      return cap;
    }
    static #react(p, r) {
      if (p.#state === 0) p.#reactions.push(r);
      else Promise.#schedule(r, p.#state, p.#value);
    }
    then(onF, onR) {
      if (!isObj(this) || !(#state in this)) throw new TypeError('Method Promise.prototype.then called on incompatible receiver ' + String(this));
      var r = { cap: Promise.#cap(species(this, Promise)), onF: onF, onR: onR };
      Promise.#react(this, r);
      return r.cap.promise;
    }
    catch(onR) { return this.then(undefined, onR); }
    finally(f) {
      if (!isObj(this)) throw new TypeError('Promise.prototype.finally called on a non-object');
      var C = species(this, Promise);
      if (typeof f !== 'function') return this.then(f, f);
      return this.then((v) => Promise.#of(C, f()).then([() => v][0]), (e) => Promise.#of(C, f()).then([() => { throw e; }][0]));
    }
    static #of(C, v) {  // PromiseResolve
      if (isObj(v) && #state in v && v.constructor === C) return v;
      var cap = Promise.#cap(C);
      (0, cap.resolve)(v);
      return cap.promise;
    }
    static resolve(v) {
      if (!isObj(this)) throw new TypeError('PromiseResolve called on non-object');
      return Promise.#of(this, v);
    }
    static reject(r) {
      var cap = Promise.#cap(this);
      (0, cap.reject)(r);
      return cap.promise;
    }
    static withResolvers() {
      var cap = Promise.#cap(this);
      return { promise: cap.promise, resolve: cap.resolve, reject: cap.reject };
    }
    static try(f, ...args) {
      if (!isObj(this)) throw new TypeError('Promise.try called on non-object');
      var v;
      try { v = f(...args); } catch (e) { var cap = Promise.#cap(this); (0, cap.reject)(e); return cap.promise; }
      return Promise.#of(this, v);
    }
    // all (0), allSettled (1), any (2), race (3)
    static #combine(C, iterable, mode) {
      var cap = Promise.#cap(C);
      try {
        var resolve = C.resolve;
        if (typeof resolve !== 'function') throw new TypeError('Promise resolve or reject function is not callable');
        var values = [], remaining = 1, index = 0;
        var finish = function () {
          if (mode === 2) { var err = new AggregateError([], 'All promises were rejected'); def(err, 'errors', values); (0, cap.reject)(err); }
          else cap.resolve(values);
        };
        for (var item of iterable) {
          var next = resolve.call(C, item);
          if (mode === 3) { next.then(cap.resolve, cap.reject); continue; }
          (function (i) {
            var called = false;
            values.push(undefined);
            remaining++;
            var slot = function (wrap) {
              return (v) => {
                if (called) return;
                called = true;
                values[i] = wrap ? wrap(v) : v;
                if (--remaining === 0) finish();
              };
            };
            if (mode === 0) next.then(slot(), cap.reject);
            else if (mode === 1) next.then(slot(function (v) { return { status: 'fulfilled', value: v }; }), slot(function (e) { return { status: 'rejected', reason: e }; }));
            else next.then(cap.resolve, slot());
          })(index++);
        }
        if (mode !== 3 && --remaining === 0) finish();
      } catch (e) { (0, cap.reject)(e); }
      return cap.promise;
    }
    static all(iterable) { return Promise.#combine(this, iterable, 0); }
    static allSettled(iterable) { return Promise.#combine(this, iterable, 1); }
    static any(iterable) { return Promise.#combine(this, iterable, 2); }
    static race(iterable) { return Promise.#combine(this, iterable, 3); }
    // allKeyed / allSettledKeyed: the promises are the object's own enumerable properties; the result has the same keys.
    static #keyed(C, obj, settled) {
      var cap = Promise.#cap(C);
      try {
        var resolve = C.resolve;
        if (typeof resolve !== 'function') throw new TypeError('Promise resolve or reject function is not callable');
        if (!isObj(obj)) throw new TypeError(String(obj) + ' is not an object');
        var keys = Reflect.ownKeys(obj), names = [], values = [], remaining = 1;
        var finish = function () {
          var out = Object.create(null);
          for (var i = 0; i < names.length; i++) out[names[i]] = values[i];
          (0, cap.resolve)(out);
        };
        for (var k = 0; k < keys.length; k++) {
          var d = Reflect.getOwnPropertyDescriptor(obj, keys[k]);
          if (d === undefined || !d.enumerable) continue;
          var item = obj[keys[k]];
          (function (i) {
            var called = false;
            names.push(keys[k]);
            values.push(undefined);
            remaining++;
            var slot = function (wrap) {
              return (v) => {
                if (called) return;
                called = true;
                values[i] = wrap ? wrap(v) : v;
                if (--remaining === 0) finish();
              };
            };
            var next = resolve.call(C, item);
            if (settled) next.then(slot(function (v) { return { status: 'fulfilled', value: v }; }), slot(function (e) { return { status: 'rejected', reason: e }; }));
            else next.then(slot(), cap.reject);
          })(names.length);
        }
        if (--remaining === 0) finish();
      } catch (e) { (0, cap.reject)(e); }
      return cap.promise;
    }
    static allKeyed(promises) { return Promise.#keyed(this, promises, false); }
    static allSettledKeyed(promises) { return Promise.#keyed(this, promises, true); }
    static get [Symbol.species]() { return this; }
    static {
      G.promiseCap = function () {
        var res, rej, p = new Promise(function (a, b) { res = a; rej = b; });
        return [p, res, rej];
      };
      // What `await v` does: V as a promise, with the two continuations as its reactions (no derived promise).
      G.awaitValue = function (v, onF, onR) {
        var p = isObj(v) && #state in v && v.constructor === Promise ? v : new Promise(function (res) { res(v); });
        Promise.#react(p, { cap: undefined, onF: onF, onR: onR });
      };
    }
  }
  Object.defineProperty(Promise.prototype, Symbol.toStringTag, { value: 'Promise', configurable: true });
  // ---- RegExp: the methods over RegExp.prototype.exec, as the specification words them ----
  var RP = RegExp.prototype, SP = String.prototype, builtinExec = RP.exec, rxRun = G.rxRun;
  function advance(s, i, unicode) {
    if (!unicode || i + 1 >= s.length) return i + 1;
    var c = s.charCodeAt(i);
    if (c < 0xD800 || c > 0xDBFF) return i + 1;
    var d = s.charCodeAt(i + 1);
    return d >= 0xDC00 && d <= 0xDFFF ? i + 2 : i + 1;
  }
  function regExpExec(R, S) {
    var exec = R.exec;
    if (typeof exec === 'function') {
      var r = exec.call(R, S);
      if (r !== null && !isObj(r)) throw new TypeError('The result of a RegExp exec method must be an object or null');
      return r;
    }
    return builtinExec.call(R, S);
  }
  function rxThis(x, name) { if (!isObj(x)) throw new TypeError('RegExp.prototype.' + name + ' called on incompatible receiver ' + String(x)); return x; }
  function isRegExp(x) {
    if (!isObj(x)) return false;
    var m = x[Symbol.match];
    return m !== undefined ? !!m : G.isRegExpObject(x);
  }
  function getSubstitution(matched, str, position, captures, named, replacement) {
    if (replacement.indexOf('$') < 0) return replacement;
    var r = '', m = captures.length, tail = position + matched.length;
    for (var i = 0; i < replacement.length; i++) {
      var c = replacement[i];
      if (c !== '$' || i + 1 >= replacement.length) { r += c; continue; }
      var d = replacement[i + 1];
      if (d === '$') { r += '$'; i++; }
      else if (d === '&') { r += matched; i++; }
      else if (d === '`') { r += str.slice(0, position); i++; }
      else if (d === "'") { if (tail < str.length) r += str.slice(tail); i++; }
      else if (d >= '0' && d <= '9') {
        var n = +d, used = 1, e = replacement[i + 2];
        if (e >= '0' && e <= '9' && n * 10 + +e >= 1 && n * 10 + +e <= m) { n = n * 10 + +e; used = 2; }
        if (n >= 1 && n <= m) { var cap = captures[n - 1]; if (cap !== undefined) r += cap; i += used; }
        else r += '$';
      } else if (d === '<' && named !== undefined) {
        var close = replacement.indexOf('>', i + 2);
        if (close < 0) r += '$';
        else { var nc = named[replacement.slice(i + 2, close)]; if (nc !== undefined) r += String(nc); i = close; }
      } else r += '$';
    }
    return r;
  }
  function toInt(x) { x = +x; return x !== x ? 0 : Math.trunc(x); }
  G.rxExec = regExpExec;
  def(RP, 'toString', function toString() { rxThis(this, 'toString'); return '/' + String(this.source) + '/' + String(this.flags); });
  Object.defineProperty(RP, 'flags', { configurable: true, get: Object.getOwnPropertyDescriptor({ get flags() {
    rxThis(this, 'flags');
    var r = '';
    if (this.hasIndices) r += 'd';
    if (this.global) r += 'g';
    if (this.ignoreCase) r += 'i';
    if (this.multiline) r += 'm';
    if (this.dotAll) r += 's';
    if (this.unicode) r += 'u';
    if (this.unicodeSets) r += 'v';
    if (this.sticky) r += 'y';
    return r;
  } }, 'flags').get });
  var rxMethods = {
    // rxRun and rxSplit do the work for a RegExp nobody has changed (PRISTINE, nfcast_js_regex.cpp), and give undefined
    // for any other: the rest of each method is the specification's algorithm.
    match(string) {
      var rx = this === null || typeof this !== 'object' ? rxThis(this, '@@match') : this, S = typeof string === 'string' ? string : `${string}`, quick = rxRun(0, rx, S);
      if (quick !== undefined) return quick;
      var flags = `${rx.flags}`;
      if (flags.indexOf('g') < 0) return regExpExec(rx, S);
      var full = flags.indexOf('u') >= 0 || flags.indexOf('v') >= 0, A = [], n = 0;
      rx.lastIndex = 0;
      for (;;) {
        var r = regExpExec(rx, S);
        if (r === null) return n === 0 ? null : A;
        var m = `${r[0]}`;
        createData(A, n++, m);
        if (m === '') rx.lastIndex = advance(S, toLen(rx.lastIndex), full);
      }
    },
    replace(string, replaceValue) {
      var rx = this === null || typeof this !== 'object' ? rxThis(this, '@@replace') : this, S = typeof string === 'string' ? string : `${string}`, functional = typeof replaceValue === 'function', acc = [], next = 0, k, pos, rep;
      if (!functional) replaceValue = `${replaceValue}`;
      var quick = rxRun(functional ? 2 : 1, rx, S, replaceValue);
      if (quick !== undefined) {
        if (!functional) return quick;
        for (var w = quick[0], end = quick.length, k = 1; k < end; k += w) {
          pos = quick[k];
          var text = quick[k + 1];
          if (w === 2) rep = replaceValue(text, pos, S);
          else if (w === 3) rep = replaceValue(text, quick[k + 2], pos, S);
          else if (w === 4) rep = replaceValue(text, quick[k + 2], quick[k + 3], pos, S);
          else {
            var list = [];
            for (var q = 1; q < w; q++) list.push(quick[k + q]);
            list.push(pos, S);
            rep = replaceValue.apply(undefined, list);
          }
          acc.push(S.slice(next, pos), typeof rep === 'string' ? rep : `${rep}`);
          next = pos + text.length;
        }
        if (next === 0 && end === 1) return S;
        acc.push(S.slice(next));
        return acc.join('');
      }
      var flags = `${rx.flags}`, global = flags.indexOf('g') >= 0, full = false, results = [], r;
      if (global) { full = flags.indexOf('u') >= 0 || flags.indexOf('v') >= 0; rx.lastIndex = 0; }
      for (;;) {
        r = regExpExec(rx, S);
        if (r === null) break;
        results.push(r);
        if (!global) break;
        if (`${r[0]}` === '') rx.lastIndex = advance(S, toLen(rx.lastIndex), full);
      }
      for (k = 0; k < results.length; k++) {
        r = results[k];
        var n = toLen(r.length), matched = `${r[0]}`, caps = [];
        pos = Math.max(Math.min(toInt(r.index), S.length), 0);
        for (var j = 1; j < n; j++) { var c = r[j]; caps.push(c === undefined ? c : `${c}`); }
        var named = r.groups;
        if (functional) {
          var args = [matched].concat(caps, pos, S);
          if (named !== undefined) args.push(named);
          rep = `${replaceValue.apply(undefined, args)}`;
        } else {
          if (named !== undefined) named = toObj(named);
          rep = getSubstitution(matched, S, pos, caps, named, replaceValue);
        }
        if (pos >= next) { acc.push(S.slice(next, pos), rep); next = pos + matched.length; }
      }
      if (next < S.length) acc.push(S.slice(next));
      return acc.join('');
    },
    search(string) {
      var rx = this === null || typeof this !== 'object' ? rxThis(this, '@@search') : this, S = typeof string === 'string' ? string : `${string}`, quick = rxRun(3, rx, S);
      if (quick !== undefined) return quick;
      var previous = rx.lastIndex;
      if (!Object.is(previous, 0)) rx.lastIndex = 0;
      var r = regExpExec(rx, S), current = rx.lastIndex;
      if (!Object.is(current, previous)) rx.lastIndex = previous;
      return r === null ? -1 : r.index;
    },
    split(string, limit) {
      var rx = rxThis(this, '@@split'), S = `${string}`, C = species(rx, RegExp), lim;
      if (C === RegExp && (limit === undefined || typeof limit === 'number')) {
        lim = limit === undefined ? 4294967295 : limit >>> 0;
        var quick = lim === 0 ? undefined : G.rxSplit(rx, S, lim);
        if (quick !== undefined) return quick;
      }
      var flags = `${rx.flags}`, full = flags.indexOf('u') >= 0 || flags.indexOf('v') >= 0;
      var splitter = new C(rx, flags.indexOf('y') >= 0 ? flags : flags + 'y'), A = [];
      lim = limit === undefined ? 4294967295 : +limit >>> 0;
      if (lim === 0) return A;
      if (S.length === 0) { if (regExpExec(splitter, S) === null) A.push(S); return A; }
      var p = 0, q = 0;
      while (q < S.length) {
        splitter.lastIndex = q;
        var z = regExpExec(splitter, S);
        if (z === null) { q = advance(S, q, full); continue; }
        var e = Math.min(toLen(splitter.lastIndex), S.length);
        if (e === p) { q = advance(S, q, full); continue; }
        A.push(S.slice(p, q));
        if (A.length === lim) return A;
        p = e;
        for (var i = 1, n = toLen(z.length); i < n; i++) { A.push(z[i]); if (A.length === lim) return A; }
        q = p;
      }
      A.push(S.slice(p));
      return A;
    },
    matchAll(string) {
      var rx = rxThis(this, '@@matchAll'), S = String(string), C = species(rx, RegExp), flags = String(rx.flags);
      var matcher = new C(rx, flags), global = flags.indexOf('g') >= 0, full = flags.indexOf('u') >= 0 || flags.indexOf('v') >= 0, done = false;
      matcher.lastIndex = toLen(rx.lastIndex);
      var it = Object.create(rxStringIteratorProto);
      new RxIter(it, function () {
        if (done) return { value: undefined, done: true };
        var r = regExpExec(matcher, S);
        if (r === null) { done = true; return { value: undefined, done: true }; }
        if (!global) { done = true; return { value: r, done: false }; }
        if (String(r[0]) === '') matcher.lastIndex = advance(S, toLen(matcher.lastIndex), full);
        return { value: r, done: false };
      });
      return it;
    }
  };
  // A matchAll iterator's step, in a private field put on the object the constructor returns.
  class RxIter extends (function (o) { return o; }) {
    #step;
    constructor(o, step) { super(o); this.#step = step; }
    static step(o) { return isObj(o) && #step in o ? o.#step : undefined; }
  }
  var rxStringIteratorProto = Object.create(G.IteratorPrototype, {
    next: { value: { next() {
      var step = RxIter.step(this);
      if (!step) throw new TypeError('next method called on incompatible receiver');
      return step();
    } }.next, writable: true, configurable: true }
  });
  Object.defineProperty(rxStringIteratorProto, Symbol.toStringTag, { value: 'RegExp String Iterator', configurable: true });
  def(RP, Symbol.match, rxMethods.match);
  def(RP, Symbol.replace, rxMethods.replace);
  def(RP, Symbol.search, rxMethods.search);
  def(RP, Symbol.split, rxMethods.split);
  def(RP, Symbol.matchAll, rxMethods.matchAll);
  G.rxSeal();
  function strThis(x, name) { if (x === undefined || x === null) throw new TypeError('String.prototype.' + name + ' called on null or undefined'); return x; }
  var nativeReplace = SP.replace, nativeReplaceAll = SP.replaceAll, nativeSplit = SP.split;
  // Only an object's Symbol.match and the like are looked up. The tests are written out: these run for every note tag.
  var symMatch = Symbol.match, symReplace = Symbol.replace, symSearch = Symbol.search, symSplit = Symbol.split, symMatchAll = Symbol.matchAll;
  function viaSymbol(o, regexp, sym, flags) {
    if (isObj(regexp)) {
      var m = regexp[sym];
      if (m !== undefined && m !== null) return m.call(regexp, o);
    }
    var S = `${o}`, rx = flags === undefined ? new RegExp(regexp) : new RegExp(regexp, flags);
    return rx[sym](S);
  }
  def(SP, 'match', function match(regexp) {
    if (this === undefined || this === null) strThis(this, 'match');
    if (typeof regexp === 'object' && regexp !== null) { var m = regexp[symMatch]; if (m !== undefined && m !== null) return m.call(regexp, this); }
    return viaSymbol(this, regexp, symMatch);
  });
  def(SP, 'search', function search(regexp) { return viaSymbol(strThis(this, 'search'), regexp, symSearch); });
  def(SP, 'matchAll', function matchAll(regexp) {
    strThis(this, 'matchAll');
    if (isObj(regexp) && isRegExp(regexp)) {
      var flags = regexp.flags;
      if (flags === undefined || flags === null) throw new TypeError('The flags of the regular expression are undefined');
      if (String(flags).indexOf('g') < 0) throw new TypeError('String.prototype.matchAll called with a non-global RegExp argument');
    }
    return viaSymbol(this, regexp, symMatchAll, 'g');
  });
  def(SP, 'replace', function replace(searchValue, replaceValue) {
    if (this === undefined || this === null) strThis(this, 'replace');
    if (typeof searchValue === 'object' && searchValue !== null || typeof searchValue === 'function') {
      var r = searchValue[symReplace];
      if (r !== undefined && r !== null) return r.call(searchValue, this, replaceValue);
    }
    return nativeReplace.call(this, searchValue, replaceValue);
  });
  def(SP, 'replaceAll', function replaceAll(searchValue, replaceValue) {
    strThis(this, 'replaceAll');
    if (isObj(searchValue)) {
      if (isRegExp(searchValue)) {
        var flags = searchValue.flags;
        if (flags === undefined || flags === null) throw new TypeError('The flags of the regular expression are undefined');
        if (String(flags).indexOf('g') < 0) throw new TypeError('replaceAll must be called with a global RegExp');
      }
      var r = searchValue[Symbol.replace];
      if (r !== undefined && r !== null) return r.call(searchValue, this, replaceValue);
    }
    var self = this;
    if (typeof replaceValue !== 'function') {
      var str = `${this}`, search = `${searchValue}`, rep = `${replaceValue}`;
      if (rep.indexOf('$') >= 0) {
        var out = '', from = 0, step1 = search.length || 1;
        for (var at = str.indexOf(search); at >= 0; at = at + step1 > str.length ? -1 : str.indexOf(search, at + step1)) {
          out += str.slice(from, at) + getSubstitution(search, str, at, [], undefined, rep);
          from = at + search.length;
        }
        return out + str.slice(from);
      }
      self = str;
      searchValue = search;
      replaceValue = rep;
    }
    return nativeReplaceAll.call(self, searchValue, replaceValue);
  });
  def(SP, 'split', function split(separator, limit) {
    if (this === undefined || this === null) strThis(this, 'split');
    if (typeof separator === 'object' && separator !== null || typeof separator === 'function') {
      var s = separator[symSplit];
      if (s !== undefined && s !== null) return s.call(separator, this, limit);
    }
    var str = `${this}`;
    if (limit !== undefined) limit = +limit >>> 0;
    return nativeSplit.call(str, separator, limit);
  });
  // ---- %TypedArray%: the methods over length and indices ----
  var TA = G.TypedArray, TP = TA.prototype, taLen = G.taLength;
  var taLength = Object.getOwnPropertyDescriptor(TP, 'length').get, taBuffer = Object.getOwnPropertyDescriptor(TP, 'buffer').get;
  // The length of a typed array that is about to be written to.
  function taWrite(t) { var n = taLen(t); if (G.taInfo(t)[4]) throw new TypeError('The buffer of the typed array is immutable'); return n; }
  function taCreate(C, args) {
    var c = args.length, r = c === 1 ? new C(args[0]) : c === 3 ? new C(args[0], args[1], args[2]) : c === 2 ? new C(args[0], args[1]) : new C(), n = taWrite(r);
    if (args.length === 1 && typeof args[0] === 'number' && n < args[0]) throw new TypeError('The species constructor returned a too short typed array');
    return r;
  }
  function taSpecies(o, args) {
    var r = taCreate(species(o, G.taInfo(o)[1]), args);
    if (G.taInfo(r)[3] !== G.taInfo(o)[3]) throw new TypeError('The species constructor returned a typed array of another content type');
    return r;
  }
  function numCmp(x, y) {
    if (x < y) return -1;
    if (x > y) return 1;
    if (x === 0 && y === 0) return Object.is(x, -0) ? (Object.is(y, -0) ? 0 : -1) : (Object.is(y, -0) ? 1 : 0);
    return x !== x ? (y !== y ? 0 : 1) : (y !== y ? -1 : 0);
  }
  var taMethods = {
    at(i) { var n = taLen(this); i = toInt(i); if (i < 0) i += n; return i < 0 || i >= n ? undefined : this[i]; },
    copyWithin(target, start, end = undefined) {
      var n = taWrite(this), to = rel(target, n, 0), from = rel(start, n, 0), fin = rel(end, n, n), count = Math.min(fin - from, n - to);
      if (count > 0) {
        n = taLen(this);
        count = Math.min(count, n - from, n - to);
        var tmp = [];
        for (var i = 0; i < count; i++) tmp.push(this[from + i]);
        for (i = 0; i < count; i++) this[to + i] = tmp[i];
      }
      return this;
    },
    every(f, t = undefined) { var n = taLen(this); callable(f); for (var i = 0; i < n; i++) if (!f.call(t, this[i], i, this)) return false; return true; },
    some(f, t = undefined) { var n = taLen(this); callable(f); for (var i = 0; i < n; i++) if (f.call(t, this[i], i, this)) return true; return false; },
    fill(value, start = undefined, end = undefined) {
      var n = taWrite(this);
      value = G.taInfo(this)[3] ? G.toBigInt(value) : +value;
      var from = rel(start, n, 0), to = rel(end, n, n);
      to = Math.min(to, taLen(this));
      for (var i = from; i < to; i++) this[i] = value;
      return this;
    },
    filter(f, t = undefined) {
      var n = taLen(this), kept = [];
      callable(f);
      for (var i = 0; i < n; i++) { var v = this[i]; if (f.call(t, v, i, this)) kept.push(v); }
      var r = taSpecies(this, [kept.length]);
      for (i = 0; i < kept.length; i++) r[i] = kept[i];
      return r;
    },
    find(f, t = undefined) { var n = taLen(this); callable(f); for (var i = 0; i < n; i++) { var v = this[i]; if (f.call(t, v, i, this)) return v; } },
    findIndex(f, t = undefined) { var n = taLen(this); callable(f); for (var i = 0; i < n; i++) if (f.call(t, this[i], i, this)) return i; return -1; },
    findLast(f, t = undefined) { var n = taLen(this); callable(f); for (var i = n - 1; i >= 0; i--) { var v = this[i]; if (f.call(t, v, i, this)) return v; } },
    findLastIndex(f, t = undefined) { var n = taLen(this); callable(f); for (var i = n - 1; i >= 0; i--) if (f.call(t, this[i], i, this)) return i; return -1; },
    forEach(f, t = undefined) { var n = taLen(this); callable(f); for (var i = 0; i < n; i++) f.call(t, this[i], i, this); },
    includes(x, from = undefined) {
      var n = taLen(this);
      if (n === 0) return false;
      for (var i = rel(from, n, 0); i < n; i++) { var v = this[i]; if (v === x || (v !== v && x !== x)) return true; }
      return false;
    },
    indexOf(x, from = undefined) {
      var n = taLen(this);
      if (n === 0) return -1;
      for (var i = rel(from, n, 0); i < n; i++) if (i in this && this[i] === x) return i;
      return -1;
    },
    lastIndexOf(x, from = undefined) {
      var n = taLen(this);
      if (n === 0) return -1;
      var i = arguments.length > 1 ? toInt(from) : n - 1;
      i = i < 0 ? n + i : (i < n - 1 ? i : n - 1);
      for (; i >= 0; i--) if (i in this && this[i] === x) return i + 0;
      return -1;
    },
    join(sep) {
      var n = taLen(this), r = '';
      sep = sep === undefined ? ',' : `${sep}`;
      for (var i = 0; i < n; i++) { var v = this[i]; if (i) r += sep; if (v !== undefined) r += String(v); }
      return r;
    },
    map(f, t = undefined) {
      var n = taLen(this);
      callable(f);
      var r = taSpecies(this, [n]);
      for (var i = 0; i < n; i++) r[i] = f.call(t, this[i], i, this);
      return r;
    },
    reduce(f, init = undefined) {
      var n = taLen(this), i = 0, acc;
      callable(f);
      if (arguments.length > 1) acc = init;
      else { if (n === 0) throw new TypeError('Reduce of empty array with no initial value'); acc = this[i++]; }
      for (; i < n; i++) acc = f(acc, this[i], i, this);
      return acc;
    },
    reduceRight(f, init = undefined) {
      var n = taLen(this), i = n - 1, acc;
      callable(f);
      if (arguments.length > 1) acc = init;
      else { if (n === 0) throw new TypeError('Reduce of empty array with no initial value'); acc = this[i--]; }
      for (; i >= 0; i--) acc = f(acc, this[i], i, this);
      return acc;
    },
    reverse() { var n = taWrite(this); for (var lo = 0, hi = n - 1; lo < hi; lo++, hi--) { var a = this[lo]; this[lo] = this[hi]; this[hi] = a; } return this; },
    set(source, offset = undefined) {
      var info = G.taInfo(this);
      if (!info[0]) throw new TypeError('TypedArray.prototype.set called on incompatible receiver');
      if (info[4]) throw new TypeError('The buffer of the typed array is immutable');
      var at = toInt(offset);
      if (at < 0) throw new RangeError('offset is out of bounds');
      var n = taLen(this), src = toObj(source), tmp = [], count;
      if (G.taInfo(src)[0]) { count = taLen(src); if (count + at > n) throw new RangeError('offset is out of bounds'); for (var i = 0; i < count; i++) tmp.push(src[i]); }
      else { count = toLen(src.length); if (count + at > n) throw new RangeError('offset is out of bounds'); for (i = 0; i < count; i++) this[at + i] = src[i]; return; }
      for (i = 0; i < count; i++) this[at + i] = tmp[i];
    },
    slice(start, end) {
      var n = taLen(this), from = rel(start, n, 0), to = rel(end, n, n), count = Math.max(to - from, 0);
      var r = taSpecies(this, [count]);
      if (count > 0) {
        to = Math.min(to, taLen(this));
        if (!G.taCopy(r, this, from, to)) for (var i = from, k = 0; i < to; i++, k++) r[k] = this[i];
      }
      return r;
    },
    sort(cmp) {
      if (cmp !== undefined) callable(cmp);
      var n = taWrite(this), vals = [];
      for (var i = 0; i < n; i++) vals.push(this[i]);
      vals = msort(vals, cmp ? function (x, y) { var v = +cmp(x, y); return v !== v ? 0 : v; } : numCmp);
      try { n = Math.min(n, taLen(this)); } catch (e) { n = 0; }  // the buffer was detached or shrunk meanwhile
      for (i = 0; i < n; i++) this[i] = vals[i];
      return this;
    },
    subarray(begin, end) {
      var info = G.taInfo(this);
      if (!info[0]) throw new TypeError('TypedArray.prototype.subarray called on incompatible receiver');
      var n = taLength.call(this), from = rel(begin, n, 0), to = rel(end, n, n);
      var args = [taBuffer.call(this), info[5] + from * info[1].BYTES_PER_ELEMENT];
      if (!(info[2] && end === undefined)) args.push(Math.max(to - from, 0));
      var made = new (species(this, info[1]))(...args);
      taLen(made);
      if (G.taInfo(made)[3] !== info[3]) throw new TypeError('The species constructor returned a typed array of another content type');
      return made;
    },
    toLocaleString() { var n = taLen(this), r = ''; for (var i = 0; i < n; i++) { var v = this[i]; if (i) r += ','; if (v !== undefined && v !== null) r += String(v.toLocaleString()); } return r; },
    toReversed() { var n = taLen(this), r = new (G.taInfo(this)[1])(n); for (var i = 0; i < n; i++) r[i] = this[n - 1 - i]; return r; },
    toSorted(cmp) {
      if (cmp !== undefined) callable(cmp);
      var n = taLen(this), r = new (G.taInfo(this)[1])(n);
      for (var i = 0; i < n; i++) r[i] = this[i];
      return taMethods.sort.call(r, cmp);
    },
    with(index, value) {
      var n = taLen(this), i = toInt(index);
      if (i < 0) i += n;
      value = G.taInfo(this)[3] ? G.toBigInt(value) : +value;
      var now = 0;
      try { now = taLen(this); } catch (e) {}  // detached by the conversion: no index is valid
      if (!(i >= 0 && i < now)) throw new RangeError('Invalid typed array index');
      var r = new (G.taInfo(this)[1])(n);
      for (var k = 0; k < n; k++) r[k] = k === i ? value : this[k];
      return r;
    }
  };
  for (var taName in taMethods) def(TP, taName, taMethods[taName]);
  def(TP, 'toString', AP.toString);
  def(TA, 'from', { from(source, f = undefined, t = undefined) {
    if (typeof this !== 'function') throw new TypeError(String(this) + ' is not a constructor');
    if (f !== undefined) callable(f);
    var m = source[Symbol.iterator], list, r;
    if (m !== undefined && m !== null) { callable(m); list = []; for (var x of { [Symbol.iterator]: function () { return m.call(source); } }) list.push(x); }
    else list = Object(source);
    var n = toLen(list.length);
    r = taCreate(this, [n]);
    for (var k = 0; k < n; k++) r[k] = f ? f.call(t, list[k], k) : list[k];
    return r;
  } }.from);
  def(TA, 'of', { of() {
    if (typeof this !== 'function') throw new TypeError(String(this) + ' is not a constructor');
    var r = taCreate(this, [arguments.length]);
    for (var k = 0; k < arguments.length; k++) r[k] = arguments[k];
    return r;
  } }.of);
  // ---- weak collections: they hold their keys strongly (nfcast-js's collector has no weak references) ----
  function weakKey(k) { return isObj(k) || (typeof k === 'symbol' && Symbol.keyFor(k) === undefined); }
  function weakFail(k, what) { throw new TypeError('Invalid value used ' + what + ': ' + (typeof k === 'symbol' ? k.toString() : String(k))); }
  class WeakMap {
    #m = new Map();
    constructor(iterable = undefined) {
      if (iterable !== undefined && iterable !== null) {
        var adder = this.set;
        callable(adder);
        for (var e of iterable) { if (!isObj(e)) throw new TypeError('Iterator value ' + String(e) + ' is not an entry object'); adder.call(this, e[0], e[1]); }
      }
    }
    get(k) { return this.#m.get(k); }
    set(k, v) { var m = this.#m; if (!weakKey(k)) weakFail(k, 'as weak map key'); m.set(k, v); return this; }
    has(k) { return this.#m.has(k); }
    delete(k) { return this.#m.delete(k); }
    getOrInsert(k, v) { var m = this.#m; if (!weakKey(k)) weakFail(k, 'as weak map key'); if (m.has(k)) return m.get(k); m.set(k, v); return v; }
    getOrInsertComputed(k, f) {
      var m = this.#m;
      if (!weakKey(k)) weakFail(k, 'as weak map key');
      callable(f);
      if (m.has(k)) return m.get(k);
      var v = f(k);
      m.set(k, v);
      return v;
    }
  }
  class WeakSet {
    #s = new Set();
    constructor(iterable = undefined) {
      if (iterable !== undefined && iterable !== null) {
        var adder = this.add;
        callable(adder);
        for (var v of iterable) adder.call(this, v);
      }
    }
    add(v) { var s = this.#s; if (!weakKey(v)) weakFail(v, 'in weak set'); s.add(v); return this; }
    has(v) { return this.#s.has(v); }
    delete(v) { return this.#s.delete(v); }
  }
  class WeakRef {
    #target;
    constructor(target) { if (!weakKey(target)) weakFail(target, 'as WeakRef target'); this.#target = target; }
    deref() { return this.#target; }
  }
  class FinalizationRegistry {
    #cleanup;
    #tokens = new Set();
    constructor(cleanup) { callable(cleanup); this.#cleanup = cleanup; }
    register(target, held, token = undefined) {
      this.#cleanup;
      if (!weakKey(target)) weakFail(target, 'as FinalizationRegistry target');
      if (target === held) throw new TypeError('The held value must not be the target');
      if (token !== undefined && !weakKey(token)) weakFail(token, 'as unregister token');
      if (token !== undefined) this.#tokens.add(token);
    }
    unregister(token) { this.#cleanup; if (!weakKey(token)) weakFail(token, 'as unregister token'); return this.#tokens.delete(token); }
    cleanupSome(f) { this.#cleanup; if (f !== undefined) callable(f); }
  }
  [[WeakMap, 'WeakMap'], [WeakSet, 'WeakSet'], [WeakRef, 'WeakRef'], [FinalizationRegistry, 'FinalizationRegistry']].map(function (c) {
    Object.defineProperty(c[0].prototype, Symbol.toStringTag, { value: c[1], configurable: true });
    def(globalThis, c[1], c[0]);
  });

  // ---- Set methods over another set-like (size, has, keys) ----
  var SetP = Set.prototype, sHas = SetP.has, sAdd = SetP.add, sDel = SetP.delete, sValues = SetP.values,
      sSize = Object.getOwnPropertyDescriptor(SetP, "size").get;
  function setRecord(o) {
    if (!isObj(o)) throw new TypeError(String(o) + ' is not an object');
    var n = +o.size;
    if (n !== n) throw new TypeError('The size of a set-like must be a number');
    n = Math.trunc(n);
    if (n < 0) throw new RangeError('The size of a set-like must not be negative');
    var has = o.has;
    callable(has);
    var keys = o.keys;
    callable(keys);
    return { o: o, size: n, has: has, keys: keys };
  }
  function setKeys(rec) {
    var it = rec.keys.call(rec.o);
    if (!isObj(it)) throw new TypeError('The keys method of a set-like must return an object');
    return { it: it, next: it.next };
  }
  function setCopy(s) { var out = new Set(), it = sValues.call(s), r; while (!(r = it.next()).done) sAdd.call(out, r.value); return out; }
  var setMethods = {
    union(other) {
      sSize.call(this);
      var rec = setRecord(other), d = setKeys(rec), out = setCopy(this);
      for (;;) { var r = step(d); if (r.done) return out; sAdd.call(out, r.value); }
    },
    intersection(other) {
      var size = sSize.call(this), rec = setRecord(other), out = new Set(), r;
      if (size <= rec.size) {
        var it = sValues.call(this);
        while (!(r = it.next()).done) if (rec.has.call(rec.o, r.value)) sAdd.call(out, r.value);
      } else {
        var d = setKeys(rec);
        while (!(r = step(d)).done) { var x = r.value; if (sHas.call(this, x)) sAdd.call(out, x); }
      }
      return out;
    },
    difference(other) {
      var size = sSize.call(this), rec = setRecord(other), out = setCopy(this), r;
      if (size <= rec.size) {
        var it = sValues.call(this);
        while (!(r = it.next()).done) if (rec.has.call(rec.o, r.value)) sDel.call(out, r.value);
      } else {
        var d = setKeys(rec);
        while (!(r = step(d)).done) sDel.call(out, r.value);
      }
      return out;
    },
    symmetricDifference(other) {
      sSize.call(this);
      var rec = setRecord(other), d = setKeys(rec), out = setCopy(this), r;
      while (!(r = step(d)).done) {
        var x = r.value;
        if (sHas.call(this, x)) sDel.call(out, x);
        else sAdd.call(out, x);
      }
      return out;
    },
    isSubsetOf(other) {
      var size = sSize.call(this), rec = setRecord(other), r;
      if (size > rec.size) return false;
      var it = sValues.call(this);
      while (!(r = it.next()).done) if (!rec.has.call(rec.o, r.value)) return false;
      return true;
    },
    isSupersetOf(other) {
      var size = sSize.call(this), rec = setRecord(other), r;
      if (size < rec.size) return false;
      var d = setKeys(rec);
      while (!(r = step(d)).done) if (!sHas.call(this, r.value)) { iterClose(d.it); return false; }
      return true;
    },
    isDisjointFrom(other) {
      var size = sSize.call(this), rec = setRecord(other), r;
      if (size <= rec.size) {
        var it = sValues.call(this);
        while (!(r = it.next()).done) if (rec.has.call(rec.o, r.value)) return false;
      } else {
        var d = setKeys(rec);
        while (!(r = step(d)).done) if (sHas.call(this, r.value)) { iterClose(d.it); return false; }
      }
      return true;
    }
  };
  for (var smName in setMethods) def(SetP, smName, setMethods[smName]);

  // ---- Map.prototype.getOrInsert and the legacy accessor methods of Object.prototype ----
  var MP = Map.prototype, mHas = MP.has, mGet = MP.get, mSet = MP.set;
  var upsert = {
    getOrInsert(k, v) { if (mHas.call(this, k)) return mGet.call(this, k); mSet.call(this, k, v); return v; },
    getOrInsertComputed(k, f) {
      mHas.call(this, k);
      callable(f);
      if (mHas.call(this, k)) return mGet.call(this, k);
      if (k === 0) k = 0;
      var v = f(k);
      mSet.call(this, k, v);
      return v;
    }
  };
  def(MP, 'getOrInsert', upsert.getOrInsert);
  def(MP, 'getOrInsertComputed', upsert.getOrInsertComputed);
  function keyOf(p) { return Reflect.ownKeys({ [p]: 0 })[0]; }
  var legacy = {
    __defineGetter__(p, f) {
      var o = toObj(this);
      callable(f);
      Object.defineProperty(o, keyOf(p), { get: f, enumerable: true, configurable: true });
    },
    __defineSetter__(p, f) {
      var o = toObj(this);
      callable(f);
      Object.defineProperty(o, keyOf(p), { set: f, enumerable: true, configurable: true });
    },
    __lookupGetter__(p) {
      var o = toObj(this), k = keyOf(p);
      for (; o !== null; o = Object.getPrototypeOf(o)) { var d = Object.getOwnPropertyDescriptor(o, k); if (d) return d.get; }
    },
    __lookupSetter__(p) {
      var o = toObj(this), k = keyOf(p);
      for (; o !== null; o = Object.getPrototypeOf(o)) { var d = Object.getOwnPropertyDescriptor(o, k); if (d) return d.set; }
    }
  };
  for (var lgName in legacy) def(Object.prototype, lgName, legacy[lgName]);

  // ---- Iterator and the iterator helpers ----
  var IP = G.IteratorPrototype;
  function iterDirect(o) {
    if (!isObj(o)) throw new TypeError(String(o) + ' is not an object');
    return { it: o, next: o.next };
  }
  function iterClose(it) { var r = it.return; if (r !== undefined && r !== null && !isObj(r.call(it))) throw new TypeError('Iterator result is not an object'); }
  function quietClose(it) { try { iterClose(it); } catch (ignored) {} }
  // A step of D = { it, next }, which it leaves in D.done and D.value: done while the step runs, for one that throws has
  // ended the iterator, which is then not closed.
  function pull(d, skip) {  // skip: the value is not read
    d.done = true;
    var r = step(d);
    if (r.done) return d;
    if (!skip) d.value = r.value;
    d.done = false;
    return d;
  }
  function step(d) { var r = d.next.call(d.it); if (!isObj(r)) throw new TypeError('Iterator result ' + String(r) + ' is not an object'); return r; }
  function Iterator() { if (new.target === undefined || new.target === Iterator) throw new TypeError('Abstract class Iterator not directly constructable'); }
  Iterator.prototype = IP;
  var iteratorStatics = {
    from(o) {
      var m, it;
      if (typeof o === 'string') { it = o[Symbol.iterator](); }
      else {
        if (!isObj(o)) throw new TypeError(String(o) + ' is not an object');
        m = o[Symbol.iterator];
        if (m === undefined || m === null) it = o;
        else { it = m.call(o); if (!isObj(it)) throw new TypeError('Result of the Symbol.iterator method is not an object'); }
      }
      var next = it.next;
      if (IP.isPrototypeOf(it)) return it;
      return new Wrap(it, next);
    },
    concat(...items) {
      var parts = [];
      for (var i = 0; i < items.length; i++) {
        var o = items[i];
        if (!isObj(o)) throw new TypeError(String(o) + ' is not an object');
        var m = o[Symbol.iterator];
        callable(m);
        parts.push({ o: o, m: m });
      }
      return new Helper(null, (function* () {
        for (var k = 0; k < parts.length; k++) {
          var it = parts[k].m.call(parts[k].o);
          if (!isObj(it)) throw new TypeError('Result of the Symbol.iterator method is not an object');
          var d = { it: it, next: it.next, done: false };
          try { while (!pull(d).done) yield d.value; }
          finally { if (!d.done) iterClose(it); }
        }
      })());
    }
  };
  def(Iterator, 'from', iteratorStatics.from);
  def(Iterator, 'concat', iteratorStatics.concat);
  // Iterator.from's wrapper of an object that does not inherit %IteratorPrototype%.
  class Wrap extends Iterator {
    #it; #next;
    constructor(it, next) { super(); this.#it = it; this.#next = next; }
    next() { return this.#next.call(this.#it); }
    return() { var it = this.#it, r = it.return; if (r === undefined || r === null) return { value: undefined, done: true }; return r.call(it); }
  }
  delete Wrap.prototype.constructor;
  // An iterator helper: a generator over the underlying iterator, which a return() before the first next() closes.
  class Helper extends Iterator {
    #gen; #under; #started = false; #running = false;
    constructor(under, gen) { super(); this.#under = under; this.#gen = gen; }
    next() {
      var g = this.#gen;
      this.#started = true;
      return g.next();
    }
    return() {
      var g = this.#gen;
      if (!this.#started) {
        this.#started = true;
        g.return();
        if (this.#under) iterClose(this.#under);
        return { value: undefined, done: true };
      }
      return g.return();
    }
  }
  delete Helper.prototype.constructor;
  Object.defineProperty(Helper.prototype, Symbol.toStringTag, { value: 'Iterator Helper', configurable: true });
  function helper(d, body) {
    return new Helper(d.it, (function* () {
      d.done = false;
      try { yield* body(function (skip) { return pull(d, skip); }); d.done = true; }
      catch (e) { if (!d.done) { d.done = true; quietClose(d.it); } throw e; }
      finally { if (!d.done) iterClose(d.it); }
    })());
  }
  function closing(it, f) { try { return f(); } catch (e) { try { iterClose(it); } catch (ignored) {} throw e; } }
  function count(it, n) {
    var v = closing(it, function () { var x = +n; if (x !== x) throw new RangeError(String(n) + ' must be positive'); x = Math.trunc(x); if (x < 0 || (x > 9007199254740991 && x !== Infinity)) throw new RangeError(String(n) + ' is out of range'); return x; });
    return v;
  }
  function fnArg(it, f) { if (typeof f !== 'function') { try { iterClose(it); } catch (ignored) {} throw new TypeError(String(f) + ' is not a function'); } }
  function thisIter(o) { if (!isObj(o)) throw new TypeError('Iterator helper called on a non-object'); return o; }
  var ipMethods = {
    map(f) {
      thisIter(this); fnArg(this, f);
      var d = iterDirect(this);
      return helper(d, function* (next) { for (var i = 0; ; i++) { var r = next(); if (r.done) return; yield f(r.value, i); } });
    },
    filter(f) {
      thisIter(this); fnArg(this, f);
      var d = iterDirect(this);
      return helper(d, function* (next) { for (var i = 0; ; i++) { var r = next(); if (r.done) return; var v = r.value; if (f(v, i)) yield v; } });
    },
    take(n) {
      thisIter(this);
      var limit = count(this, n), d = iterDirect(this);
      return helper(d, function* (next) { for (var left = limit; left > 0; left--) { var r = next(); if (r.done) return; yield r.value; } if (!d.done) { d.done = true; iterClose(d.it); } });
    },
    drop(n) {
      thisIter(this);
      var limit = count(this, n), d = iterDirect(this);
      return helper(d, function* (next) {
        for (var left = limit; left > 0; left--) { if (next(true).done) return; }
        for (;;) { var r = next(); if (r.done) return; yield r.value; }
      });
    },
    flatMap(f) {
      thisIter(this); fnArg(this, f);
      var d = iterDirect(this);
      return helper(d, function* (next) {
        for (var i = 0; ; i++) {
          var r = next();
          if (r.done) return;
          var inner = f(r.value, i);
          if (!isObj(inner)) throw new TypeError(String(inner) + ' is not an object');
          var m = inner[Symbol.iterator], it;
          if (m === undefined || m === null) it = inner;
          else { it = m.call(inner); if (!isObj(it)) throw new TypeError('Result of the Symbol.iterator method is not an object'); }
          var di = { it: it, next: it.next, done: false };
          try { while (!pull(di).done) yield di.value; }
          catch (e) { if (!di.done) { di.done = true; quietClose(it); } throw e; }
          finally { if (!di.done) iterClose(it); }
        }
      });
    },
    reduce(f, init = undefined) {
      thisIter(this); fnArg(this, f);
      var d = iterDirect(this), acc, i = 0, r;
      if (arguments.length > 1) acc = init;
      else { r = step(d); if (r.done) throw new TypeError('Reduce of a done iterator with no initial value'); acc = r.value; i = 1; }
      for (;; i++) { r = step(d); if (r.done) return acc; var v = r.value, k = i; acc = closing(d.it, function () { return f(acc, v, k); }); }
    },
    toArray() { thisIter(this); var d = iterDirect(this), out = []; for (;;) { var r = step(d); if (r.done) return out; out.push(r.value); } },
    forEach(f) {
      thisIter(this); fnArg(this, f);
      var d = iterDirect(this);
      for (var i = 0; ; i++) { var r = step(d); if (r.done) return; var v = r.value, k = i; closing(d.it, function () { f(v, k); }); }
    },
    some(f) {
      thisIter(this); fnArg(this, f);
      var d = iterDirect(this);
      for (var i = 0; ; i++) { var r = step(d); if (r.done) return false; var v = r.value, k = i; if (closing(d.it, function () { return f(v, k); })) { iterClose(d.it); return true; } }
    },
    every(f) {
      thisIter(this); fnArg(this, f);
      var d = iterDirect(this);
      for (var i = 0; ; i++) { var r = step(d); if (r.done) return true; var v = r.value, k = i; if (!closing(d.it, function () { return f(v, k); })) { iterClose(d.it); return false; } }
    },
    find(f) {
      thisIter(this); fnArg(this, f);
      var d = iterDirect(this);
      for (var i = 0; ; i++) { var r = step(d); if (r.done) return undefined; var v = r.value, k = i; if (closing(d.it, function () { return f(v, k); })) { iterClose(d.it); return v; } }
    }
  };
  for (var ipName in ipMethods) def(IP, ipName, ipMethods[ipName]);
  // ---- Iterator.prototype includes / join / chunks / windows ----
  function badArg(it, err) { try { iterClose(it); } catch (ignored) {} throw err; }
  function sizeArg(it, n, what) {
    if (typeof n !== 'number' || n !== n || n !== Math.trunc(n) || n === Infinity || n === -Infinity) badArg(it, new TypeError(what + ' must be an integral number'));
    if (n < 1 || n > 4294967295) badArg(it, new RangeError(what + ' is out of range'));
    return n;
  }
  var ipMore = {
    includes(x, skip = undefined) {
      thisIter(this);
      var toSkip = 0;
      if (skip !== undefined) {
        if (typeof skip !== 'number' || skip !== skip || (skip !== Math.trunc(skip))) badArg(this, new TypeError('skippedElements must be an integral number'));
        if (skip < 0 || (skip !== Infinity && skip > 9007199254740991)) badArg(this, new RangeError('skippedElements is out of range'));
        toSkip = skip;
      }
      var d = iterDirect(this);
      for (var skipped = 0; ; ) {
        var r = step(d);
        if (r.done) return false;
        var v = r.value;
        if (skipped < toSkip) skipped++;
        else if (v === x || (v !== v && x !== x)) { iterClose(d.it); return true; }
      }
    },
    join(sep) {
      var it = thisIter(this);
      sep = sep === undefined ? ',' : closing(it, function () { return String(sep); });
      var d = iterDirect(it), out = '';
      for (var first = true; ; first = false) {
        var r = step(d);
        if (r.done) return out;
        var v = r.value;
        if (!first) out += sep;
        if (v !== undefined && v !== null) out += closing(it, function () { return String(v); });
      }
    },
    chunks(size) {
      thisIter(this);
      size = sizeArg(this, size, 'chunkSize');
      var d = iterDirect(this);
      return helper(d, function* (next) {
        var buf = [];
        for (;;) {
          var r = next();
          if (r.done) { if (buf.length) yield buf; return; }
          buf.push(r.value);
          if (buf.length === size) { var full = buf; buf = []; yield full; }
        }
      });
    },
    windows(size, undersized = undefined) {
      thisIter(this);
      size = sizeArg(this, size, 'windowSize');
      if (undersized === undefined) undersized = 'only-full';
      if (undersized !== 'only-full' && undersized !== 'allow-partial') badArg(this, new TypeError('undersized must be "only-full" or "allow-partial"'));
      var d = iterDirect(this);
      return helper(d, function* (next) {
        var buf = [];
        for (;;) {
          var r = next();
          if (r.done) { if (undersized === 'allow-partial' && buf.length > 0 && buf.length < size) yield buf.slice(); return; }
          if (buf.length === size) buf.shift();
          buf.push(r.value);
          if (buf.length === size) yield buf.slice();
        }
      });
    }
  };
  for (var imName in ipMore) def(IP, imName, ipMore[imName]);

  // ---- String well-formedness, RegExp.escape ----
  function thisStr(x) { if (x === undefined || x === null) throw new TypeError('String.prototype method called on null or undefined'); return `${x}`; }
  var wellFormed = {
    isWellFormed() {
      var s = thisStr(this);
      for (var i = 0; i < s.length; i++) {
        var c = s.charCodeAt(i);
        if (c >= 0xD800 && c <= 0xDBFF) { var d = s.charCodeAt(i + 1); if (!(d >= 0xDC00 && d <= 0xDFFF)) return false; i++; }
        else if (c >= 0xDC00 && c <= 0xDFFF) return false;
      }
      return true;
    },
    toWellFormed() {
      var s = thisStr(this), out = '', from = 0;
      for (var i = 0; i < s.length; i++) {
        var c = s.charCodeAt(i), lone = false;
        if (c >= 0xD800 && c <= 0xDBFF) { var d = s.charCodeAt(i + 1); if (d >= 0xDC00 && d <= 0xDFFF) i++; else lone = true; }
        else if (c >= 0xDC00 && c <= 0xDFFF) lone = true;
        if (lone) { out += s.slice(from, i) + '\uFFFD'; from = i + 1; }
      }
      return out + s.slice(from);
    }
  };
  def(String.prototype, 'isWellFormed', wellFormed.isWellFormed);
  def(String.prototype, 'toWellFormed', wellFormed.toWellFormed);
  def(RegExp, 'escape', { escape(s) {
    if (typeof s !== 'string') throw new TypeError('RegExp.escape requires a string');
    var out = '', hex = function (n, w) { var h = n.toString(16); while (h.length < w) h = '0' + h; return h; };
    for (var i = 0; i < s.length; i++) {
      var c = s.charCodeAt(i), ch = s[i];
      if (i === 0 && ((c >= 48 && c <= 57) || (c >= 65 && c <= 90) || (c >= 97 && c <= 122))) out += '\\x' + hex(c, 2);
      else if ('^$\\.*+?()[]{}|/'.indexOf(ch) >= 0) out += '\\' + ch;
      else if (c >= 9 && c <= 13) out += '\\' + 'tnvfr'[c - 9];
      else if (c >= 0xD800 && c <= 0xDBFF && s.charCodeAt(i + 1) >= 0xDC00 && s.charCodeAt(i + 1) <= 0xDFFF) { out += ch + s[i + 1]; i++; }
      else if (",-=<>#&!%:;@~'`\"".indexOf(ch) >= 0 || c === 0x20 || c === 0xA0 || c === 0xFEFF || c === 0x1680 || (c >= 0x2000 && c <= 0x200A) ||
               c === 0x2028 || c === 0x2029 || c === 0x202F || c === 0x205F || c === 0x3000 || (c >= 0xD800 && c <= 0xDFFF)) out += c <= 0xFF ? '\\x' + hex(c, 2) : '\\u' + hex(c, 4);
      else out += ch;
    }
    return out;
  } }.escape);

  // ---- Explicit resource management: SuppressedError, DisposableStack, AsyncDisposableStack ----
  function SuppressedError(error, suppressed, message) {
    var e = G.makeError(new.target, SuppressedError.prototype, message);
    def(e, 'error', error);
    def(e, 'suppressed', suppressed);
    return e;
  }
  errorClass(SuppressedError, 'SuppressedError');
  function disposer(v, key, what) {
    if (!isObj(v)) throw new TypeError(String(v) + ' is not an object');
    var m = v[key];
    if (m === undefined || m === null) return undefined;
    if (typeof m !== 'function') throw new TypeError(what + ' is not a function');
    return m;
  }
  function stackOpen(disposed) { if (disposed) throw new ReferenceError('The stack is already disposed'); }
  class DisposableStack {
    #stack = []; #disposed = false;
    get disposed() { return this.#disposed; }
    dispose() {
      if (this.#disposed) return undefined;
      this.#disposed = true;
      var stack = this.#stack, has = false, err;
      this.#stack = [];
      for (var i = stack.length - 1; i >= 0; i--) {
        try { stack[i].m.call(stack[i].v); } catch (e) { err = has ? new SuppressedError(e, err) : e; has = true; }
      }
      if (has) throw err;
    }
    use(v) {
      stackOpen(this.#disposed);
      if (v === undefined || v === null) return v;
      var m = disposer(v, Symbol.dispose, 'Symbol.dispose');
      if (m === undefined) throw new TypeError('The value is not disposable');
      this.#stack.push({ v: v, m: m });
      return v;
    }
    adopt(v, onDispose) {
      stackOpen(this.#disposed);
      callable(onDispose);
      this.#stack.push({ v: undefined, m: function () { onDispose(v); } });
      return v;
    }
    defer(onDispose) {
      stackOpen(this.#disposed);
      callable(onDispose);
      this.#stack.push({ v: undefined, m: onDispose });
    }
    move() {
      stackOpen(this.#disposed);
      var out = new DisposableStack();
      out.#stack = this.#stack;
      this.#stack = [];
      this.#disposed = true;
      return out;
    }
  }
  def(DisposableStack.prototype, Symbol.dispose, DisposableStack.prototype.dispose, true);
  Object.defineProperty(DisposableStack.prototype, Symbol.toStringTag, { value: 'DisposableStack', configurable: true });
  def(globalThis, 'DisposableStack', DisposableStack);
  async function disposeAll(stack, has = false, err = undefined) {  // HAS, ERR: what the block threw
    var needsAwait = false, awaited = false;
    for (var i = stack.length - 1; i >= 0; i--) {
      var r = stack[i];
      if (r.m === undefined) { needsAwait = true; continue; }
      try {
        var x = r.m.call(r.v);
        if (r.a) { if (r.sync) x = undefined; await x; awaited = true; }
      } catch (e) { err = has ? new SuppressedError(e, err) : e; has = true; }
    }
    if (needsAwait && !awaited) await undefined;
    if (has) throw err;
  }
  // What `using` declarations compile to (see wrap_using in the parser).
  G.badTarget = function () { throw new ReferenceError('Invalid left-hand side in assignment'); };
  G.usingStack = function () { return { s: [], h: false, e: undefined }; };
  G.usingAdd = function (u, v) {
    if (v === undefined || v === null) return v;
    var m = disposer(v, Symbol.dispose, 'Symbol.dispose');
    if (m === undefined) throw new TypeError('The value is not disposable');
    u.s.push({ v: v, m: m, a: false });
    return v;
  };
  G.usingAddAsync = function (u, v) {
    if (v === undefined || v === null) { u.s.push({ v: undefined, m: undefined, a: true }); return v; }
    var m = disposer(v, Symbol.asyncDispose, 'Symbol.asyncDispose'), sync = false;
    if (m === undefined) { m = disposer(v, Symbol.dispose, 'Symbol.dispose'); sync = true; }
    if (m === undefined) throw new TypeError('The value is not disposable');
    u.s.push({ v: v, m: m, a: true, sync: sync });
    return v;
  };
  G.usingFail = function (u, e) { u.h = true; u.e = e; };
  G.usingDone = function (u) {
    var s = u.s;
    for (var i = s.length - 1; i >= 0; i--) {
      try { s[i].m.call(s[i].v); } catch (e) { u.e = u.h ? new SuppressedError(e, u.e) : e; u.h = true; }
    }
    if (u.h) throw u.e;
  };
  G.usingDoneAsync = function (u) {
    if (!u.s.length) { if (u.h) throw u.e; return; }  // nothing to await
    return disposeAll(u.s, u.h, u.e);
  };
  class AsyncDisposableStack {
    #stack = []; #disposed = false;
    get disposed() { return this.#disposed; }
    disposeAsync() {
      try {
        if (this.#disposed) return Promise.resolve(undefined);
        this.#disposed = true;
        var stack = this.#stack;
        this.#stack = [];
      } catch (e) { return Promise.reject(e); }
      return disposeAll(stack);
    }
    use(v) {
      stackOpen(this.#disposed);
      if (v === undefined || v === null) { this.#stack.push({ v: undefined, m: undefined, a: true }); return v; }
      var m = disposer(v, Symbol.asyncDispose, 'Symbol.asyncDispose'), sync = false;
      if (m === undefined) { m = disposer(v, Symbol.dispose, 'Symbol.dispose'); sync = true; }
      if (m === undefined) throw new TypeError('The value is not disposable');
      this.#stack.push({ v: v, m: m, a: true, sync: sync });
      return v;
    }
    adopt(v, onDispose) {
      stackOpen(this.#disposed);
      callable(onDispose);
      this.#stack.push({ v: undefined, m: function () { return onDispose(v); }, a: true });
      return v;
    }
    defer(onDispose) {
      stackOpen(this.#disposed);
      callable(onDispose);
      this.#stack.push({ v: undefined, m: onDispose, a: true });
    }
    move() {
      stackOpen(this.#disposed);
      var out = new AsyncDisposableStack();
      out.#stack = this.#stack;
      this.#stack = [];
      this.#disposed = true;
      return out;
    }
  }
  def(AsyncDisposableStack.prototype, Symbol.asyncDispose, AsyncDisposableStack.prototype.disposeAsync, true);
  Object.defineProperty(AsyncDisposableStack.prototype, Symbol.toStringTag, { value: 'AsyncDisposableStack', configurable: true });
  def(globalThis, 'AsyncDisposableStack', AsyncDisposableStack);
  def(IP, Symbol.dispose, { [Symbol.dispose]() { var r = this.return; if (r !== undefined && r !== null) r.call(this); } }[Symbol.dispose]);

  // ---- Iterator.zip and Iterator.zipKeyed ----
  function getIter(o) {
    var m = o[Symbol.iterator];
    callable(m);
    var it = m.call(o);
    if (!isObj(it)) throw new TypeError('Result of the Symbol.iterator method is not an object');
    return { it: it, next: it.next };
  }
  function flattenable(o) {
    if (!isObj(o)) throw new TypeError(String(o) + ' is not an object');
    var m = o[Symbol.iterator], it = o;
    if (m !== undefined && m !== null) { it = m.call(o); if (!isObj(it)) throw new TypeError('Result of the Symbol.iterator method is not an object'); }
    return { it: it, next: it.next };
  }
  // Closes LIST from its end and throws E, whatever the closing does.
  function closeThrow(list, e) {
    for (var i = list.length - 1; i >= 0; i--) { try { iterClose(list[i].it); } catch (ignored) {} }
    throw e;
  }
  function zipOptions(options) {
    if (options === undefined) options = Object.create(null);
    else if (!isObj(options)) throw new TypeError('options must be an object');
    var mode = options.mode, pad;
    if (mode === undefined) mode = 'shortest';
    if (mode !== 'shortest' && mode !== 'longest' && mode !== 'strict') throw new TypeError('mode must be "shortest", "longest" or "strict"');
    if (mode === 'longest') { pad = options.padding; if (pad !== undefined && !isObj(pad)) throw new TypeError('padding must be an object'); }
    return { mode: mode, pad: pad };
  }
  function zipCore(iters, mode, padding, finish) {
    var open = iters.slice();
    function drop(d) { var i = open.indexOf(d); if (i >= 0) open.splice(i, 1); }
    // Closes what is still open, last first; an error given (HAS) wins over those of the closing.
    function closeAll(err, has) {
      var list = open;
      open = [];
      for (var i = list.length - 1; i >= 0; i--) {
        try {
          var r = list[i].it.return;
          if (r !== undefined && r !== null) { r = r.call(list[i].it); if (!has && !isObj(r)) throw new TypeError('Iterator result ' + String(r) + ' is not an object'); }
        } catch (e) { if (!has) { has = true; err = e; } }
      }
      if (has) throw err;
    }
    var gen = (function* () {
      var n = iters.length;
      if (n === 0) return;
      for (;;) {
        var results = [];
        for (var i = 0; i < n; i++) {
          var d = iters[i], v, done = false;
          if (d === null) v = padding[i];
          else {
            try { var r = step(d); done = !!r.done; if (!done) v = r.value; } catch (e) { drop(d); closeAll(e, true); }
            if (done) {
              drop(d);
              if (mode === 'shortest') { closeAll(); return; }
              if (mode === 'strict') {
                if (i !== 0) closeAll(new TypeError('The iterators do not have the same length'), true);
                for (var k = 1; k < n; k++) {
                  var end;
                  try { end = !!step(iters[k]).done; } catch (e) { drop(iters[k]); closeAll(e, true); }
                  if (end) drop(iters[k]);
                  else closeAll(new TypeError('The iterators do not have the same length'), true);
                }
                return;
              }
              if (open.length === 0) return;
              iters[i] = null;
              v = padding[i];
            }
          }
          results.push(v);
        }
        var out = finish(results), resumed = false;
        try { yield out; resumed = true; } finally { if (!resumed) closeAll(); }
      }
    })();
    return new Helper({ return: function () { closeAll(); return {}; } }, gen);
  }
  var zipStatics = {
    zip(iterables, options = undefined) {
      if (!isObj(iterables)) throw new TypeError(String(iterables) + ' is not an object');
      var opt = zipOptions(options), iters = [], padding = [], input = getIter(iterables), r, v;
      for (;;) {
        try { r = step(input); if (r.done) break; v = r.value; } catch (e) { closeThrow(iters, e); }
        try { iters.push(flattenable(v)); } catch (e) { closeThrow([input].concat(iters), e); }
      }
      var n = iters.length;
      if (opt.mode === 'longest') {
        if (opt.pad === undefined) { for (var i = 0; i < n; i++) padding.push(undefined); }
        else {
          var pi, more = true;
          try { pi = getIter(opt.pad); } catch (e) { closeThrow(iters, e); }
          for (var j = 0; j < n; j++) {
            if (more) { try { r = step(pi); if (r.done) more = false; else padding.push(r.value); } catch (e) { closeThrow(iters, e); } }
            if (!more) padding.push(undefined);
          }
          if (more) {
            try { var c = pi.it.return; if (c !== undefined && c !== null && !isObj(c.call(pi.it))) throw new TypeError('Iterator result is not an object'); }
            catch (e) { closeThrow(iters, e); }
          }
        }
      }
      return zipCore(iters, opt.mode, padding, function (results) { return results; });
    },
    zipKeyed(iterables, options = undefined) {
      if (!isObj(iterables)) throw new TypeError(String(iterables) + ' is not an object');
      var opt = zipOptions(options), iters = [], padding = [], keys = [], all = Reflect.ownKeys(iterables);
      for (var i = 0; i < all.length; i++) {
        try {
          var d = Reflect.getOwnPropertyDescriptor(iterables, all[i]);
          if (d === undefined || !d.enumerable) continue;
          var v = iterables[all[i]];
          if (v === undefined) continue;
          keys.push(all[i]);
          iters.push(flattenable(v));
        } catch (e) { closeThrow(iters, e); }
      }
      if (opt.mode === 'longest') {
        for (var j = 0; j < keys.length; j++) {
          if (opt.pad === undefined) padding.push(undefined);
          else { try { padding.push(opt.pad[keys[j]]); } catch (e) { closeThrow(iters, e); } }
        }
      }
      return zipCore(iters, opt.mode, padding, function (results) {
        var o = Object.create(null);
        for (var k = 0; k < keys.length; k++) o[keys[k]] = results[k];
        return o;
      });
    }
  };
  def(Iterator, 'zip', zipStatics.zip);
  def(Iterator, 'zipKeyed', zipStatics.zipKeyed);

  // ---- JSON.parse's reviver and JSON.stringify's replacer, over the native text conversion ----
  var nativeParse = JSON.parse, nativeStringify = JSON.stringify, isRawJSON = JSON.isRawJSON;
  def(JSON, 'parse', { parse(text, reviver) {
    if (typeof reviver !== 'function') return nativeParse(text);
    // Each value's record is [value, its source text (a primitive's), the records of what is in it].
    var top = G.jsonRecords(text);
    function put(o, k, nv) {
      if (nv === undefined) Reflect.deleteProperty(o, k);
      else Reflect.defineProperty(o, k, { value: nv, writable: true, enumerable: true, configurable: true });
    }
    function walk(holder, key, rec) {
      var val = holder[key], kids;
      if (rec !== undefined && !Object.is(rec[0], val)) rec = undefined;  // a reviver call before this one changed it
      if (isObj(val)) {
        kids = rec === undefined ? undefined : rec[2];
        if (Array.isArray(val)) { for (var i = 0, n = toLen(val.length); i < n; i++) put(val, String(i), walk(val, String(i), kids && i < kids.length ? kids[i] : undefined)); }
        else { var keys = Object.keys(val); for (var j = 0; j < keys.length; j++) put(val, keys[j], walk(val, keys[j], kids && kids[keys[j]])); }
      }
      return reviver.call(holder, key, val, rec !== undefined && rec[1] !== undefined ? { source: rec[1] } : {});
    }
    return walk({ '': top[0] }, '', top);
  } }.parse);
  def(JSON, 'stringify', { stringify(value, replacer, space) {
    var fn, list;
    if (typeof replacer === 'function') fn = replacer;
    else if (Array.isArray(replacer)) {
      list = [];
      for (var i = 0, n = toLen(replacer.length); i < n; i++) {
        var e = replacer[i], item;
        if (typeof e === 'string') item = e;
        else if (typeof e === 'number') item = String(e);
        else if (isObj(e) && G.boxed(e) !== undefined && G.boxed(e) !== 'boolean') item = `${e}`;
        else continue;
        if (list.indexOf(item) < 0) list.push(item);
      }
    }
    if (isObj(space)) { var sk = G.boxed(space); if (sk === 'number') space = +space; else if (sk === 'string') space = `${space}`; }
    if (fn === undefined && list === undefined) return nativeStringify(value, undefined, space);
    // The value as the replacer leaves it, copied into plain objects and arrays the native conversion then writes.
    var stack = [];
    function prop(holder, key) {
      var v = holder[key];
      if (isObj(v) || typeof v === 'bigint') { var tj = v.toJSON; if (typeof tj === 'function') v = tj.call(v, key); }
      if (fn !== undefined) v = fn.call(holder, key, v);
      if (typeof v === 'bigint') throw new TypeError('Do not know how to serialize a BigInt');
      if (!isObj(v)) return typeof v === 'symbol' ? undefined : v;
      var box = G.boxed(v);
      if (box === 'number') return +v;
      if (box === 'string') return `${v}`;
      if (box !== undefined) v = G.unbox(v);
      if (typeof v === 'bigint') throw new TypeError('Do not know how to serialize a BigInt');
      if (box !== undefined) return v;
      if (typeof v === 'function') return undefined;
      if (isRawJSON(v)) return v;
      if (stack.indexOf(v) >= 0) throw new TypeError('Converting circular structure to JSON');
      stack.push(v);
      var out;
      if (Array.isArray(v)) {
        out = [];
        for (var i = 0, n = toLen(v.length); i < n; i++) { var x = prop(v, String(i)); out.push(x === undefined ? null : x); }
      } else {
        out = {};
        var keys = list !== undefined ? list : Object.keys(v);
        for (var j = 0; j < keys.length; j++) {
          var y = prop(v, keys[j]);
          if (y !== undefined) Reflect.defineProperty(out, keys[j], { value: y, writable: true, enumerable: true, configurable: true });
        }
      }
      stack.pop();
      return out;
    }
    return nativeStringify(prop({ '': value }, ''), undefined, space);
  } }.stringify);

  // ---- Proxy: the traps and their invariants (the native object model calls these with the target and the handler) ----
  function trapOf(h, name) { var t = h[name]; if (t === undefined || t === null) return undefined; callable(t); return t; }
  function sameDesc(a, b) {
    return Object.is(a.value, b.value) && a.get === b.get && a.set === b.set && a.writable === b.writable && a.enumerable === b.enumerable && a.configurable === b.configurable;
  }
  // Whether DESC may be applied over CUR on an object that is (not) EXT: ValidateAndApplyPropertyDescriptor without the apply.
  function compatible(ext, desc, cur) {
    if (cur === undefined) return ext;
    if (!cur.configurable) {
      if (desc.configurable === true) return false;
      if ('enumerable' in desc && desc.enumerable !== cur.enumerable) return false;
      var accDesc = 'get' in desc || 'set' in desc, dataDesc = 'value' in desc || 'writable' in desc, accCur = 'get' in cur;
      if (!accDesc && !dataDesc) return true;
      if (accDesc !== accCur) return false;
      if (accCur) {
        if ('get' in desc && desc.get !== cur.get) return false;
        if ('set' in desc && desc.set !== cur.set) return false;
      } else if (!cur.writable) {
        if (desc.writable === true) return false;
        if ('value' in desc && !Object.is(desc.value, cur.value)) return false;
      }
    }
    return true;
  }
  function toDesc(o) {
    if (!isObj(o)) throw new TypeError('Property description must be an object');
    var d = {};
    if ('enumerable' in o) d.enumerable = !!o.enumerable;
    if ('configurable' in o) d.configurable = !!o.configurable;
    if ('value' in o) d.value = o.value;
    if ('writable' in o) d.writable = !!o.writable;
    if ('get' in o) { var g = o.get; if (g !== undefined && typeof g !== 'function') throw new TypeError('Getter must be a function'); d.get = g; }
    if ('set' in o) { var s = o.set; if (s !== undefined && typeof s !== 'function') throw new TypeError('Setter must be a function'); d.set = s; }
    if (('get' in d || 'set' in d) && ('value' in d || 'writable' in d)) throw new TypeError('Invalid property descriptor. Cannot both specify accessors and a value or writable attribute');
    return d;
  }
  function complete(d) {
    if ('get' in d || 'set' in d) { if (!('get' in d)) d.get = undefined; if (!('set' in d)) d.set = undefined; }
    else { if (!('value' in d)) d.value = undefined; if (!('writable' in d)) d.writable = false; }
    if (!('enumerable' in d)) d.enumerable = false;
    if (!('configurable' in d)) d.configurable = false;
    return d;
  }
  G.pxGet = function (t, h, k, r) {
    var trap = trapOf(h, 'get');
    if (trap === undefined) return Reflect.get(t, k, r);
    var v = trap.call(h, t, k, r), d = Reflect.getOwnPropertyDescriptor(t, k);
    if (d !== undefined && !d.configurable) {
      if ('value' in d && !d.writable && !Object.is(v, d.value)) throw new TypeError("'get' on proxy: the value differs from the target's read-only, non-configurable property");
      if (!('value' in d) && d.get === undefined && v !== undefined) throw new TypeError("'get' on proxy: the target's non-configurable accessor has no getter");
    }
    return v;
  };
  G.pxSet = function (t, h, k, v, r) {
    var trap = trapOf(h, 'set');
    if (trap === undefined) return Reflect.set(t, k, v, r);
    if (!trap.call(h, t, k, v, r)) return false;
    var d = Reflect.getOwnPropertyDescriptor(t, k);
    if (d !== undefined && !d.configurable) {
      if ('value' in d && !d.writable && !Object.is(v, d.value)) throw new TypeError("'set' on proxy: the target's property is read-only and non-configurable");
      if (!('value' in d) && d.set === undefined) throw new TypeError("'set' on proxy: the target's non-configurable accessor has no setter");
    }
    return true;
  };
  G.pxHas = function (t, h, k) {
    var trap = trapOf(h, 'has');
    if (trap === undefined) return Reflect.has(t, k);
    var r = !!trap.call(h, t, k);
    if (!r) {
      var d = Reflect.getOwnPropertyDescriptor(t, k);
      if (d !== undefined && (!d.configurable || !Reflect.isExtensible(t))) throw new TypeError("'has' on proxy: the target's property cannot be reported as absent");
    }
    return r;
  };
  G.pxDelete = function (t, h, k) {
    var trap = trapOf(h, 'deleteProperty');
    if (trap === undefined) return Reflect.deleteProperty(t, k);
    if (!trap.call(h, t, k)) return false;
    var d = Reflect.getOwnPropertyDescriptor(t, k);
    if (d === undefined) return true;
    if (!d.configurable) throw new TypeError("'deleteProperty' on proxy: the target's property is non-configurable");
    if (!Reflect.isExtensible(t)) throw new TypeError("'deleteProperty' on proxy: the target is not extensible");
    return true;
  };
  G.pxGetOwn = function (t, h, k) {
    var trap = trapOf(h, 'getOwnPropertyDescriptor');
    if (trap === undefined) return Reflect.getOwnPropertyDescriptor(t, k);
    var r = trap.call(h, t, k), d = Reflect.getOwnPropertyDescriptor(t, k);
    if (r !== undefined && !isObj(r)) throw new TypeError("'getOwnPropertyDescriptor' on proxy: the trap returned neither an object nor undefined");
    if (r === undefined) {
      if (d === undefined) return undefined;
      if (!d.configurable || !Reflect.isExtensible(t)) throw new TypeError("'getOwnPropertyDescriptor' on proxy: the target's property cannot be reported as absent");
      return undefined;
    }
    var ext = Reflect.isExtensible(t), res = complete(toDesc(r));
    if (!compatible(ext, res, d)) throw new TypeError("'getOwnPropertyDescriptor' on proxy: the descriptor is incompatible with the target's property");
    if (!res.configurable) {
      if (d === undefined || d.configurable) throw new TypeError("'getOwnPropertyDescriptor' on proxy: a configurable or absent property was reported as non-configurable");
      if ('writable' in res && !res.writable && d.writable) throw new TypeError("'getOwnPropertyDescriptor' on proxy: a writable property was reported as non-configurable and read-only");
    }
    return res;
  };
  G.pxDefine = function (t, h, k, desc) {
    var trap = trapOf(h, 'defineProperty');
    if (trap === undefined) return Reflect.defineProperty(t, k, desc);
    var given = toDesc(desc), shown = {}, order = ['value', 'writable', 'get', 'set', 'enumerable', 'configurable'];
    for (var i = 0; i < 6; i++) if (order[i] in given) shown[order[i]] = given[order[i]];
    if (!trap.call(h, t, k, shown)) return false;
    var d = Reflect.getOwnPropertyDescriptor(t, k), ext = Reflect.isExtensible(t), nonConfig = given.configurable === false;
    if (d === undefined) {
      if (!ext) throw new TypeError("'defineProperty' on proxy: the target is not extensible");
      if (nonConfig) throw new TypeError("'defineProperty' on proxy: a non-configurable property that the target lacks was defined");
    } else {
      if (!compatible(ext, given, d)) throw new TypeError("'defineProperty' on proxy: the descriptor is incompatible with the target's property");
      if (nonConfig && d.configurable) throw new TypeError("'defineProperty' on proxy: the target's property is configurable");
      if ('value' in d && !d.configurable && d.writable && given.writable === false) throw new TypeError("'defineProperty' on proxy: the target's property is writable");
    }
    return true;
  };
  G.pxKeys = function (t, h) {
    var trap = trapOf(h, 'ownKeys');
    if (trap === undefined) return Reflect.ownKeys(t);
    var r = trap.call(h, t);
    if (!isObj(r)) throw new TypeError("'ownKeys' on proxy: the trap did not return an object");
    var keys = [], n = toLen(r.length);
    for (var i = 0; i < n; i++) {
      var k = r[i];
      if (typeof k !== 'string' && typeof k !== 'symbol') throw new TypeError("'ownKeys' on proxy: a key is neither a string nor a symbol");
      if (keys.indexOf(k) >= 0) throw new TypeError("'ownKeys' on proxy: the trap returned a duplicate key");
      keys.push(k);
    }
    var ext = Reflect.isExtensible(t), own = Reflect.ownKeys(t), fixed = [], loose = [];
    for (var j = 0; j < own.length; j++) {
      var d = Reflect.getOwnPropertyDescriptor(t, own[j]);
      (d !== undefined && !d.configurable ? fixed : loose).push(own[j]);
    }
    if (ext && fixed.length === 0) return keys;
    var left = keys.slice();
    function take(list) {
      for (var x = 0; x < list.length; x++) {
        var at = left.indexOf(list[x]);
        if (at < 0) throw new TypeError("'ownKeys' on proxy: the result lacks a key of the target");
        left.splice(at, 1);
      }
    }
    take(fixed);
    if (ext) return keys;
    take(loose);
    if (left.length) throw new TypeError("'ownKeys' on proxy: the result has a key the non-extensible target lacks");
    return keys;
  };
  G.pxGetProto = function (t, h) {
    var trap = trapOf(h, 'getPrototypeOf');
    if (trap === undefined) return Reflect.getPrototypeOf(t);
    var p = trap.call(h, t);
    if (p !== null && !isObj(p)) throw new TypeError("'getPrototypeOf' on proxy: the trap returned neither an object nor null");
    if (Reflect.isExtensible(t)) return p;
    if (p !== Reflect.getPrototypeOf(t)) throw new TypeError("'getPrototypeOf' on proxy: the non-extensible target has another prototype");
    return p;
  };
  G.pxSetProto = function (t, h, p) {
    var trap = trapOf(h, 'setPrototypeOf');
    if (trap === undefined) return Reflect.setPrototypeOf(t, p);
    if (!trap.call(h, t, p)) return false;
    if (Reflect.isExtensible(t)) return true;
    if (p !== Reflect.getPrototypeOf(t)) throw new TypeError("'setPrototypeOf' on proxy: the non-extensible target has another prototype");
    return true;
  };
  G.pxIsExt = function (t, h) {
    var trap = trapOf(h, 'isExtensible');
    if (trap === undefined) return Reflect.isExtensible(t);
    var r = !!trap.call(h, t);
    if (r !== Reflect.isExtensible(t)) throw new TypeError("'isExtensible' on proxy: the result differs from the target's");
    return r;
  };
  G.pxPrevent = function (t, h) {
    var trap = trapOf(h, 'preventExtensions');
    if (trap === undefined) return Reflect.preventExtensions(t);
    var r = !!trap.call(h, t);
    if (r && Reflect.isExtensible(t)) throw new TypeError("'preventExtensions' on proxy: the target is still extensible");
    return r;
  };
  G.pxApply = function (t, h, self, args) {
    var trap = trapOf(h, 'apply');
    if (trap === undefined) return Reflect.apply(t, self, args);
    return trap.call(h, t, self, args);
  };
  G.pxConstruct = function (t, h, args, nt) {
    var trap = trapOf(h, 'construct');
    if (trap === undefined) return Reflect.construct(t, args, nt);
    var o = trap.call(h, t, args, nt);
    if (!isObj(o)) throw new TypeError("'construct' on proxy: the trap did not return an object");
    return o;
  };

  G.toDesc = toDesc;
  G.arrayIter = function (o, what) {
    return (function* () {
      for (var i = 0; i < toLen(o.length); i++) yield what === 0 ? i : what === 1 ? o[i] : [i, o[i]];
    })();
  };
  // Object.preventExtensions (1), seal (2) and freeze (3) of a proxy, through its traps.
  G.pxFreeze = function (o, level) {
    if (!Reflect.preventExtensions(o)) throw new TypeError("'preventExtensions' on proxy: trap returned falsish");
    if (level < 2) return;
    var keys = Reflect.ownKeys(o);
    for (var i = 0; i < keys.length; i++) {
      var d = { configurable: false };
      if (level === 3) { var cur = Reflect.getOwnPropertyDescriptor(o, keys[i]); if (cur === undefined) continue; if ('value' in cur) d.writable = false; }
      if (!Reflect.defineProperty(o, keys[i], d)) throw new TypeError("'defineProperty' on proxy: trap returned falsish");
    }
  };
  // Object.isExtensible (0), isSealed (2), isFrozen (3).
  G.pxIsFrozen = function (o, level) {
    var ext = Reflect.isExtensible(o);
    if (level === 0) return ext;
    if (ext) return false;
    var keys = Reflect.ownKeys(o);
    for (var i = 0; i < keys.length; i++) {
      var d = Reflect.getOwnPropertyDescriptor(o, keys[i]);
      if (d !== undefined && (d.configurable || (level === 3 && 'value' in d && d.writable))) return false;
    }
    return true;
  };
  def(Proxy, 'revocable', { revocable(target, handler) {
    var p = new Proxy(target, handler);
    return { proxy: p, revoke: [() => { G.pxRevoke(p); }][0] };
  } }.revocable);

  // ---- Modules: namespace objects, the order of evaluation (with top-level await), import() ----
  // DEFER: the namespace of `import defer`, over the module record M: any use of an exported name evaluates the module
  // first (synchronously), and `then` is not a name of it, so that a promise can hold one.
  G.makeNamespace = function (names, get, m) {
    if (m) names = names.filter(function (k) { return k !== 'then'; });
    function ensure(k) {
      if (!m || typeof k === 'symbol' || k === 'then') return;
      if (m.status !== 'evaluated' && !modReady(m, [])) throw new TypeError('A deferred module cannot be evaluated synchronously now');
      G.modEvaluate(m);
      if (m.hasError) throw m.error;
    }
    var target = Object.create(null);
    for (var i = 0; i < names.length; i++) Object.defineProperty(target, names[i], { value: undefined, writable: true, enumerable: true, configurable: false });
    Object.defineProperty(target, Symbol.toStringTag, { value: m ? 'Deferred Module' : 'Module' });
    Object.preventExtensions(target);
    function has(k) { return typeof k === 'string' && names.indexOf(k) >= 0; }
    var traps = {
      get: function (t, k) { ensure(k); return has(k) ? get(k) : t[k]; },
      getOwnPropertyDescriptor: function (t, k) {
        ensure(k);
        if (!has(k)) return Reflect.getOwnPropertyDescriptor(t, k);
        return { value: get(k), writable: true, enumerable: true, configurable: false };
      },
      set: function () { return false; },
      defineProperty: function (t, k, d) {
        if (typeof k === 'symbol') return Reflect.defineProperty(t, k, d);
        ensure(k);
        if (!has(k)) return false;
        var cur = get(k);
        if (d.configurable === true || d.enumerable === false || 'get' in d || 'set' in d || d.writable === false) return false;
        return 'value' in d ? Object.is(d.value, cur) : true;
      },
      deleteProperty: function (t, k) { ensure(k); return typeof k === 'symbol' ? Reflect.deleteProperty(t, k) : !has(k); }
    };
    if (m) {
      traps.has = function (t, k) { ensure(k); return Reflect.has(t, k); };
      traps.ownKeys = function (t) { ensure(''); return Reflect.ownKeys(t); };
    }
    return new Proxy(target, traps);
  };
  // ReadyForSyncExecution: nothing it needs is under way or awaits.
  function modReady(m, seen) {
    if (seen.indexOf(m) >= 0 || m.status === 'evaluated') return true;
    seen.push(m);
    if (m.status !== undefined || m.async) return false;
    return m.deps.every(function (d) { return modReady(d, seen); });
  }
  // GatherAsynchronousTransitiveDependencies: what a deferred import evaluates at once, because it awaits.
  function modAsyncDeps(m, seen, out) {
    if (seen.indexOf(m) >= 0) return out;
    seen.push(m);
    if (m.status === 'evaluating' || m.status === 'evaluated') return out;
    if (m.async) { if (out.indexOf(m) < 0) out.push(m); return out; }
    m.deps.forEach(function (d) { modAsyncDeps(d, seen, out); });
    return out;
  }
  // A module record (made by modLoad) is { deps, async, run, ns }; the fields below are the specification's
  // (InnerModuleEvaluation and the async module execution steps). A status of undefined is "linked".
  var asyncOrder = 0;
  function modInner(m, stack, index) {
    if (m.status === 'evaluating-async' || m.status === 'evaluated') { if (m.hasError) throw m.error; return index; }
    if (m.status === 'evaluating') return index;
    m.status = 'evaluating';
    m.dfsIndex = m.dfsAncestor = index++;
    m.pending = 0;
    m.asyncParents = [];
    stack.push(m);
    var list = [];
    m.deps.forEach(function (d, k) {
      if (m.deferred[k]) modAsyncDeps(d, [], []).forEach(function (x) { if (list.indexOf(x) < 0) list.push(x); });
      else if (list.indexOf(d) < 0) list.push(d);
    });
    for (var i = 0; i < list.length; i++) {
      var req = list[i];
      index = modInner(req, stack, index);
      if (req.status === 'evaluating') { if (req.dfsAncestor < m.dfsAncestor) m.dfsAncestor = req.dfsAncestor; }
      else { req = req.cycleRoot; if (req.hasError) throw req.error; }
      if (typeof req.order === 'number') { m.pending++; req.asyncParents.push(m); }
    }
    if (m.pending > 0 || m.async) {
      m.order = asyncOrder++;
      if (m.pending === 0) modRunAsync(m);
    } else {
      m.run();
    }
    if (m.dfsAncestor === m.dfsIndex) {
      for (;;) {
        var done = stack.pop();
        done.status = done.order === undefined ? 'evaluated' : 'evaluating-async';
        done.cycleRoot = m;
        if (done === m) break;
      }
    }
    return index;
  }
  function modRunAsync(m) {
    var p;
    try { p = Promise.resolve(m.run()); } catch (e) { p = Promise.reject(e); }
    p.then(function () { modFulfilled(m); }, function (e) { modRejected(m, e); });
  }
  function modGather(m, list) {
    for (var i = 0; i < m.asyncParents.length; i++) {
      var p = m.asyncParents[i];
      if (list.indexOf(p) >= 0 || p.cycleRoot.hasError) continue;
      if (--p.pending === 0) { list.push(p); if (!p.async) modGather(p, list); }
    }
  }
  function modFulfilled(m) {
    if (m.status === 'evaluated') return;
    m.order = 'done';
    m.status = 'evaluated';
    if (m.cap) m.cap[1](undefined);
    var list = [];
    modGather(m, list);
    list.sort(function (x, y) { return x.order - y.order; });
    for (var i = 0; i < list.length; i++) {
      var p = list[i];
      if (p.status === 'evaluated') continue;
      if (p.async) { modRunAsync(p); continue; }
      try { p.run(); } catch (e) { modRejected(p, e); continue; }
      p.order = 'done';
      p.status = 'evaluated';
      if (p.cap) p.cap[1](undefined);
    }
  }
  function modRejected(m, e) {
    if (m.status === 'evaluated') return;
    m.hasError = true;
    m.error = e;
    m.status = 'evaluated';
    m.order = 'done';
    if (m.cap) m.cap[2](e);
    for (var i = 0; i < m.asyncParents.length; i++) modRejected(m.asyncParents[i], e);
  }
  // Evaluates a linked module and what it imports: a promise for its completion.
  G.modEvaluate = function (m) {
    if (m.status === 'evaluating-async' || m.status === 'evaluated') m = m.cycleRoot;
    if (m.cap) return m.cap[0];
    var stack = [], cap = G.promiseCap();
    m.cap = cap;
    try {
      modInner(m, stack, 0);
    } catch (e) {
      for (var i = 0; i < stack.length; i++) { stack[i].status = 'evaluated'; stack[i].hasError = true; stack[i].error = e; stack[i].cycleRoot = stack[i]; }
      cap[2](e);
      return cap[0];
    }
    if (typeof m.order !== 'number') cap[1](undefined);
    return cap[0];
  };
  G.modMain = function (spec, referrer) {
    var st = { failed: false, error: undefined };
    G.modEvaluate(G.modLoad(spec, referrer)).then(undefined, function (e) { st.failed = true; st.error = e; });
    return st;
  };
  // The `type` of an import()'s options, undefined when it has none.
  function importType(options) {
    if (options === undefined) return undefined;
    if (!isObj(options)) throw new TypeError('The second argument of import() must be an object');
    var attrs = options.with, seen = [], type;
    if (attrs === undefined) return undefined;
    if (!isObj(attrs)) throw new TypeError("The 'with' option of import() must be an object");
    Object.keys(attrs).forEach(function (k) { seen.push([k, attrs[k]]); });
    seen.forEach(function (e) {
      if (typeof e[1] !== 'string') throw new TypeError('Import attribute value must be a string');
      if (e[0] === 'type') type = e[1];
    });
    seen.forEach(function (e) { if (e[0] !== 'type') throw new TypeError("Import attribute '" + e[0] + "' is not supported"); });
    return type;
  }
  // The default export of a module that is not JavaScript, from its text (its bytes, one a character, for 'bytes').
  G.importData = function (type, text) {
    if (type === 'text') return text;
    if (type === 'json') return JSON.parse(text);
    var bytes = new Uint8Array(text.length);
    for (var i = 0; i < text.length; i++) bytes[i] = text.charCodeAt(i);
    return new Uint8Array(bytes.buffer.transferToImmutable());
  };
  G.dynImport = function (spec, referrer, options) {
    var cap = G.promiseCap(), type;
    try { spec = String(spec); type = importType(options); } catch (e) { cap[2](e); return cap[0]; }
    Promise.resolve().then(function () {
      var m = G.modLoad(spec, referrer, type);
      return G.modEvaluate(m).then(function () { return m.ns(); });
    }).then(cap[1], cap[2]);
    return cap[0];
  };

  // import.defer(x): only what awaits below the module is evaluated now.
  G.dynImportDefer = function (spec, referrer, options) {
    var cap = G.promiseCap();
    try { spec = String(spec); importType(options); } catch (e) { cap[2](e); return cap[0]; }
    Promise.resolve().then(function () {
      var m = G.modLoad(spec, referrer);
      return Promise.all(modAsyncDeps(m, [], []).map(function (d) { return G.modEvaluate(d); })).then(function () { return m.deferNs(); });
    }).then(cap[1], cap[2]);
    return cap[0];
  };

  // import.source(x): module sources are WebAssembly's; a JavaScript module has none.
  G.dynImportSource = function (spec, referrer, options) {
    var cap = G.promiseCap();
    try { spec = String(spec); importType(options); } catch (e) { cap[2](e); return cap[0]; }
    cap[2](new SyntaxError('Source phase import is not available for ' + spec));
    return cap[0];
  };

  G.srImport = function (spec, referrer, ok, bad) { G.dynImport(spec, referrer).then(ok, bad); };
  class ShadowRealm {
    #realm;
    constructor() { this.#realm = G.srNew(); }
    evaluate(sourceText) {
      if (!isObj(this) || !(#realm in this)) throw new TypeError('ShadowRealm.prototype.evaluate called on something that is not a ShadowRealm');
      if (typeof sourceText !== 'string') throw new TypeError('ShadowRealm.prototype.evaluate takes a string');
      return G.srEval(this.#realm, sourceText);
    }
    importValue(specifier, exportName) {
      if (!isObj(this) || !(#realm in this)) throw new TypeError('ShadowRealm.prototype.importValue called on something that is not a ShadowRealm');
      specifier = `${specifier}`;
      if (typeof exportName !== 'string') throw new TypeError('ShadowRealm.prototype.importValue takes the name of an export');
      var cap = G.promiseCap();
      G.srLoad(this.#realm, specifier, function (ns) {
        var v;
        try {
          if (!Object.prototype.hasOwnProperty.call(ns, exportName)) throw 0;
          v = G.srWrap(ns[exportName]);
        } catch (e) {
          cap[2](new TypeError(`The module '${specifier}' has no export '${exportName}' that can leave the ShadowRealm`));
          return;
        }
        cap[1](v);
      }, function () { cap[2](new TypeError(`The module '${specifier}' failed to load in the ShadowRealm`)); });
      return cap[0];
    }
  }
  Object.defineProperty(ShadowRealm.prototype, Symbol.toStringTag, { value: 'ShadowRealm', configurable: true });
  def(globalThis, 'ShadowRealm', ShadowRealm);

  // Iterator.prototype is %IteratorPrototype%; its constructor and toStringTag are accessors (web compatibility).
  Object.defineProperty(Iterator, 'prototype', { writable: false });
  function weirdAccessor(key, value, what) {
    Object.defineProperty(IP, key, { configurable: true, enumerable: false,
      get: function () { return value; },
      set: function (v) {
        if (!isObj(this)) throw new TypeError(what + ' setter called on a non-object');
        if (this === IP) throw new TypeError('Cannot assign to ' + what + ' of the iterator prototype');
        if (Object.prototype.hasOwnProperty.call(this, key)) this[key] = v;
        else Object.defineProperty(this, key, { value: v, writable: true, enumerable: true, configurable: true });
      } });
  }
  weirdAccessor('constructor', Iterator, 'constructor');
  weirdAccessor(Symbol.toStringTag, 'Iterator', 'Symbol.toStringTag');
  def(globalThis, 'Iterator', Iterator);

  // a built-in function inherits from Function.prototype: the async function is behind a plain one
  var fromAsyncBody = { async fromAsync(items, f, t) {
    var C = this, mapping = f !== undefined, out, i = 0, v;
    if (mapping) callable(f);
    var am = items[Symbol.asyncIterator], sm = am === undefined || am === null ? items[Symbol.iterator] : undefined;
    if ((am !== undefined && am !== null) || (sm !== undefined && sm !== null)) {
      out = typeof C === 'function' && C !== Array ? new C() : [];
      for await (v of (am !== undefined && am !== null ? { [Symbol.asyncIterator]() { return am.call(items); } } : { [Symbol.iterator]() { return sm.call(items); } })) {
        if (mapping) v = await f.call(t, v, i);
        Object.defineProperty(out, i++, { value: v, writable: true, enumerable: true, configurable: true });
      }
      out.length = i;
      return out;
    }
    var like = Object(items), n = toLen(like.length);
    out = typeof C === 'function' && C !== Array ? new C(n) : new Array(n);
    for (; i < n; i++) {
      v = await like[i];
      if (mapping) v = await f.call(t, v, i);
      Object.defineProperty(out, i, { value: v, writable: true, enumerable: true, configurable: true });
    }
    out.length = n;
    return out;
  } }.fromAsync;
  def(Array, 'fromAsync', function fromAsync(items, f = undefined, t = undefined) { return fromAsyncBody.call(this, items, f, t); });
  // Leaving a `for await` early: the promise of what return() gives (undefined: there is none), an object once settled;
  // the quiet one is for leaving by an exception, which nothing return() does replaces.
  G.asyncClose = function (it) {
    var m = it.return;
    if (m === undefined || m === null) return undefined;
    return Promise.resolve(m.call(it)).then(function (r) { if (!isObj(r)) throw new TypeError('Iterator result ' + String(r) + ' is not an object'); });
  };
  G.asyncCloseQuiet = function (it) {
    try {
      var m = it.return;
      if (m === undefined || m === null) return undefined;
      return Promise.resolve(m.call(it)).then(undefined, function () {});
    } catch (e) { return undefined; }
  };
  // What `for await` walks: the object's async iterator, or its sync one with each value awaited.
  G.asyncIter = function (obj) {
    var m = obj[Symbol.asyncIterator];
    if (m !== undefined && m !== null) {
      callable(m);
      var it = m.call(obj);
      if (!isObj(it)) throw new TypeError('Result of the Symbol.asyncIterator method is not an object');
      return it;
    }
    m = obj[Symbol.iterator];
    if (typeof m !== 'function') throw new TypeError(String(obj) + ' is not async iterable');
    var s = m.call(obj);
    if (!isObj(s)) throw new TypeError('Result of the Symbol.iterator method is not an object');
    var next = s.next;
    // A sync iterator seen as an async one: each value is awaited, and a rejected one closes the iterator.
    function settle(r, close) {
      if (!isObj(r)) throw new TypeError('Iterator result ' + String(r) + ' is not an object');
      var done = !!r.done;
      var value = r.value, closes = !done && close, p;
      function shut() { try { var m = s.return; if (m !== undefined && m !== null) m.call(s); } catch (x) {} }
      try { p = Promise.resolve(value); } catch (e) { if (closes) shut(); throw e; }
      return p.then(function (v) { return { value: v, done: done }; }, closes ? function (e) { shut(); throw e; } : undefined);
    }
    return { next: function (v) {
      try {
        return settle(arguments.length ? next.call(s, v) : next.call(s), true);
      } catch (e) { return Promise.reject(e); }
    }, return: function (v) {
      try {
        var m = s.return;
        if (m === undefined || m === null) return Promise.resolve({ value: v, done: true });
        return settle(arguments.length ? m.call(s, v) : m.call(s), false);
      } catch (e) { return Promise.reject(e); }
    }, throw: function (v) {
      try {
        var m = s.throw;
        if (m === undefined || m === null) {
          var c = s.return;
          if (c !== undefined && c !== null && !isObj(c.call(s))) throw new TypeError('Iterator result is not an object');
          throw new TypeError('The iterator does not provide a throw method');
        }
        return settle(arguments.length ? m.call(s, v) : m.call(s), true);
      } catch (e) { return Promise.reject(e); }
    } };
  };
  def(G.AsyncIteratorPrototype, Symbol.asyncDispose, { [Symbol.asyncDispose]() {
    try {
      var m = this.return;
      if (m === undefined) return Promise.resolve(undefined);
      return Promise.resolve(m.call(this)).then(function () {});
    } catch (e) { return Promise.reject(e); }
  } }[Symbol.asyncDispose]);
  G.delegateNoThrow = async function (it) {
    var m = it.return;
    if (m !== undefined && m !== null && !isObj(await m.call(it))) throw new TypeError('Iterator result is not an object');
    throw new TypeError('The iterator does not provide a throw method');
  };
  def(globalThis, 'Promise', Promise);
  def(globalThis, 'queueMicrotask', function queueMicrotask(f) { callable(f); enqueue(f); });
  def(Object, 'fromEntries', function fromEntries(entries) {
    var o = {};
    for (var e of entries) {
      if (!isObj(e)) throw new TypeError('Iterator value ' + String(e) + ' is not an entry object');
      var k = e[0], v = e[1];
      createData(o, typeof k === 'symbol' ? k : `${k}`, v);
    }
    return o;
  });
  // ---- Error.prototype.stack (ERROR_STACK): the setter gives the receiver a `stack` property of its own ----
  var EP = Error.prototype, ownDesc = Reflect.getOwnPropertyDescriptor, defProp = Reflect.defineProperty, ownKeys = Reflect.ownKeys;
  Object.defineProperty(EP, 'stack', { configurable: true, enumerable: false, get: G.errorStackGet, set: ownDesc({ set stack(v) {
    if (!isObj(this)) throw new TypeError('Error.prototype.stack setter called on a non-object');
    if (typeof v !== 'string') throw new TypeError('The stack of an error must be a string');
    if (this === EP) throw new TypeError('Cannot set the stack of Error.prototype');
    if (ownDesc(this, 'stack') !== undefined) this.stack = v;
    else if (!defProp(this, 'stack', { value: v, writable: true, enumerable: true, configurable: true })) throw new TypeError('Cannot define property stack, object is not extensible');
  } }, 'stack').set });
  def(String, 'raw', function raw(template, ...substitutions) {
    if (template === undefined || template === null) throw new TypeError('Cannot convert undefined or null to object');
    var rawValue = Object(template).raw;
    if (rawValue === undefined || rawValue === null) throw new TypeError('Cannot convert undefined or null to object');
    var literals = Object(rawValue), n = toLen(literals.length), r = '';
    for (var i = 0; i < n; i++) {
      r += `${literals[i]}`;
      if (i + 1 < n && i < substitutions.length) r += `${substitutions[i]}`;
    }
    return r;
  });
  def(Object, 'getOwnPropertyDescriptors', function getOwnPropertyDescriptors(object) {
    if (object === undefined || object === null) throw new TypeError('Cannot convert undefined or null to object');
    var o = Object(object), keys = ownKeys(o), r = {};
    for (var i = 0; i < keys.length; i++) {
      var d = ownDesc(o, keys[i]);
      if (d !== undefined) defProp(r, keys[i], { value: d, writable: true, enumerable: true, configurable: true });
    }
    return r;
  });
  var MapCtor = Map, mapGet = Map.prototype.get, mapSet = Map.prototype.set;
  def(MapCtor, 'groupBy', function groupBy(items, callback) {
    if (items === undefined || items === null) throw new TypeError(String(items) + ' is not iterable');
    callable(callback);
    var m = new MapCtor(), k = 0;
    for (var v of items) {
      var key = callback(v, k++), group = mapGet.call(m, key);
      if (group === undefined) { group = []; mapSet.call(m, key, group); }
      group[group.length] = v;
    }
    return m;
  });
  // Math.sumPrecise: the exact sum, rounded once. The partials are non-overlapping doubles (Shewchuk); a sum that
  // passes the largest double is carried in OVERFLOW, counted in units of 2**1024.
  def(Math, 'sumPrecise', function sumPrecise(items) {
    if (items === undefined || items === null) throw new TypeError(String(items) + ' is not iterable');
    var partials = [], overflow = 0, TWO1024 = 2 ** 1023 * 2, MAX = 1.7976931348623157e308, HALF = 2 ** 1023;
    var sawNaN = false, sawPos = false, sawNeg = false, allMinusZero = true;
    function twoSum(a, b) { var s = a + b, bb = s - a; return [s, (a - (s - bb)) + (b - bb)]; }
    for (var x of items) {
      if (typeof x !== 'number') throw new TypeError('Math.sumPrecise takes numbers only');
      if (x !== x) { sawNaN = true; continue; }
      if (x === Infinity) { sawPos = true; continue; }
      if (x === -Infinity) { sawNeg = true; continue; }
      if (!Object.is(x, -0)) allMinusZero = false;
      if (x === 0) continue;
      var used = 0;
      for (var i = 0; i < partials.length; i++) {
        var y = partials[i];
        if (Math.abs(x) < Math.abs(y)) { var t = x; x = y; y = t; }
        var hi = x + y, lo;
        if (hi === Infinity || hi === -Infinity) {  // the pair passed the largest double: take 2**1024 out of it
          var sign = hi === Infinity ? 1 : -1;
          overflow += sign;
          x = (x - sign * HALF) - sign * HALF;
          if (Math.abs(x) < Math.abs(y)) { t = x; x = y; y = t; }
          hi = x + y;
        }
        lo = y - (hi - x);
        if (lo !== 0) partials[used++] = lo;
        x = hi;
      }
      partials.length = used;
      if (x !== 0) partials.push(x);
    }
    if (sawNaN || (sawPos && sawNeg)) return NaN;
    if (sawPos) return Infinity;
    if (sawNeg) return -Infinity;
    if (allMinusZero) return -0;
    var n = partials.length - 1, hi2 = 0, lo2 = 0;
    if (overflow !== 0) {
      var next = n >= 0 ? partials[n] : 0;
      n--;
      if (Math.abs(overflow) > 1 || (overflow > 0 && next > 0) || (overflow < 0 && next < 0)) return overflow > 0 ? Infinity : -Infinity;
      // one unit of 2**1024 against a partial of the other sign: halve, add, double
      var r2 = twoSum(overflow * HALF, next / 2);
      hi2 = r2[0]; lo2 = r2[1] * 2;
      if (Math.abs(2 * hi2) === Infinity) {
        if (hi2 > 0) return hi2 === HALF && lo2 === -(2 ** 970) && n >= 0 && partials[n] < 0 ? MAX : Infinity;
        return hi2 === -HALF && lo2 === 2 ** 970 && n >= 0 && partials[n] > 0 ? -MAX : -Infinity;
      }
      if (lo2 !== 0) { partials[n + 1] = lo2; n++; lo2 = 0; }
      hi2 *= 2;
    }
    while (n >= 0) {
      var a = hi2, b = partials[n--];
      hi2 = a + b;
      lo2 = b - (hi2 - a);
      if (lo2 !== 0) break;
    }
    // a half-way case rounds by what is left below it
    if (n >= 0 && ((lo2 < 0 && partials[n] < 0) || (lo2 > 0 && partials[n] > 0))) {
      var d = lo2 * 2, z = hi2 + d;
      if (d === z - hi2) hi2 = z;
    }
    return hi2;
  });
  var symValueOf = Symbol.prototype.valueOf;
  defProp(Symbol.prototype, Symbol.toPrimitive, { value: ownDesc({ [Symbol.toPrimitive](hint) { return symValueOf.call(this); } }, Symbol.toPrimitive).value, writable: false, enumerable: false, configurable: true });
  var unscopables = Object.create(null);
  ['at', 'copyWithin', 'entries', 'fill', 'find', 'findIndex', 'findLast', 'findLastIndex', 'flat', 'flatMap', 'includes', 'keys', 'toReversed', 'toSorted', 'toSpliced', 'values'].forEach(function (k) { unscopables[k] = true; });
  defProp(AP, Symbol.unscopables, { value: unscopables, writable: false, enumerable: false, configurable: true });
  // ---- Atomics: one agent, so each operation is the plain one; wait cannot be woken, waitAsync by the program itself ----
  var Atomics = {}, atomicKinds = [Int8Array, Uint8Array, Int16Array, Uint16Array, Int32Array, Uint32Array, BigInt64Array, BigUint64Array];
  var sabLength = ownDesc(SharedArrayBuffer.prototype, 'byteLength').get;
  function atomicsShared(ta) { try { sabLength.call(taBuffer.call(ta)); return true; } catch (e) { return false; } }
  function atomicsKind(ta, waitable, writes) {
    var info = G.taInfo(ta), C = info[1], ok = false;
    if (info[0]) for (var i = 0; i < atomicKinds.length; i++) if (atomicKinds[i] === C) ok = waitable ? C === Int32Array || C === BigInt64Array : true;
    if (!ok) throw new TypeError(waitable ? 'Atomics.wait and notify need an Int32Array or a BigInt64Array' : 'Atomics operations need an integer typed array');
    if (writes) taWrite(ta); else taLen(ta);
    return info;
  }
  function atomicsIndex(ta, index) {
    var n = taLen(ta), i = index === undefined ? 0 : +index;
    i = i !== i ? 0 : Math.trunc(i);
    if (i < 0 || i >= n) throw new RangeError('Invalid atomic access index');
    return i;
  }
  // The operand as the element type holds it, so that the arithmetic below is the element's (modular) one.
  function atomicsValue(info, v) {
    if (info[3]) v = G.toBigInt(v);
    else { v = +v; v = v !== v ? 0 : (Math.trunc(v) || 0); }
    var cell = new info[1](1);
    cell[0] = v;
    return [v, cell[0]];
  }
  function atomicsRecheck(ta, i) { if (i >= taLen(ta)) throw new RangeError('Invalid atomic access index'); }
  function atomicsModify(op) {
    return function (typedArray, index, value) {
      var info = atomicsKind(typedArray, false, true), i = atomicsIndex(typedArray, index), v = atomicsValue(info, value)[1];
      atomicsRecheck(typedArray, i);
      var old = typedArray[i];
      typedArray[i] = op(old, v);
      return old;
    };
  }
  def(Atomics, 'add', atomicsModify(function (a, b) { return a + b; }));
  def(Atomics, 'and', atomicsModify(function (a, b) { return a & b; }));
  def(Atomics, 'exchange', atomicsModify(function (a, b) { return b; }));
  def(Atomics, 'or', atomicsModify(function (a, b) { return a | b; }));
  def(Atomics, 'sub', atomicsModify(function (a, b) { return a - b; }));
  def(Atomics, 'xor', atomicsModify(function (a, b) { return a ^ b; }));
  def(Atomics, 'compareExchange', function compareExchange(typedArray, index, expectedValue, replacementValue) {
    var info = atomicsKind(typedArray, false, true), i = atomicsIndex(typedArray, index);
    var expected = atomicsValue(info, expectedValue)[1], replacement = atomicsValue(info, replacementValue)[1];
    atomicsRecheck(typedArray, i);
    var old = typedArray[i];
    if (old === expected) typedArray[i] = replacement;
    return old;
  });
  def(Atomics, 'isLockFree', function isLockFree(size) { var n = +size; n = n !== n ? 0 : Math.trunc(n); return n === 1 || n === 2 || n === 4 || n === 8; });
  def(Atomics, 'load', function load(typedArray, index) {
    atomicsKind(typedArray, false);
    var i = atomicsIndex(typedArray, index);
    atomicsRecheck(typedArray, i);
    return typedArray[i];
  });
  def(Atomics, 'store', function store(typedArray, index, value) {
    var info = atomicsKind(typedArray, false, true), i = atomicsIndex(typedArray, index), v = atomicsValue(info, value)[0];
    atomicsRecheck(typedArray, i);
    typedArray[i] = v;
    return v;
  });
  def(Atomics, 'notify', function notify(typedArray, index, count) {
    atomicsKind(typedArray, true);
    var i = atomicsIndex(typedArray, index), c;
    if (count !== undefined) { c = +count; c = c !== c ? 0 : Math.trunc(c); }
    else c = Infinity;
    return atomicsShared(typedArray) ? G.wake(typedArray.buffer, typedArray.byteOffset + i * typedArray.BYTES_PER_ELEMENT, c > 0 ? c : 0) : 0;
  });
  def(Atomics, 'pause', function pause(N = undefined) {
    if (N !== undefined && !(typeof N === 'number' && Number.isInteger(N))) throw new TypeError('Atomics.pause takes an integral number');
  });
  def(Atomics, 'wait', function wait(typedArray, index, value, timeout) {
    var info = atomicsKind(typedArray, true);
    if (!atomicsShared(typedArray)) throw new TypeError('Atomics.wait needs a typed array over a SharedArrayBuffer');
    var i = atomicsIndex(typedArray, index), v = info[3] ? G.toBigInt(value) : (+value) | 0, t = +timeout;
    return typedArray[i] !== v ? 'not-equal' : 'timed-out';
  });
  def(Atomics, 'waitAsync', function waitAsync(typedArray, index, value, timeout) {
    var info = atomicsKind(typedArray, true);
    if (!atomicsShared(typedArray)) throw new TypeError('Atomics.waitAsync needs a typed array over a SharedArrayBuffer');
    var i = atomicsIndex(typedArray, index), v = info[3] ? G.toBigInt(value) : (+value) | 0, t = +timeout;
    if (typedArray[i] !== v) return { async: false, value: 'not-equal' };
    if (t <= 0) return { async: false, value: 'timed-out' };
    return { async: true, value: new Promise(function (resolve) {
      G.waiter(typedArray.buffer, resolve, typedArray.byteOffset + i * typedArray.BYTES_PER_ELEMENT, t !== t ? Infinity : t);
    }) };
  });
  defProp(Atomics, Symbol.toStringTag, { value: 'Atomics', writable: false, enumerable: false, configurable: true });
  def(globalThis, 'Atomics', Atomics);
  // ---- Uint8Array to and from base64 and hex ----
  var U8 = Uint8Array, b64Std = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/', b64Url = b64Std.slice(0, 62) + '-_', hexDigits = '0123456789abcdef';
  function u8This(x, name) { var info = G.taInfo(x); if (!info[0] || info[6] !== 1) throw new TypeError('Uint8Array.prototype.' + name + ' called on incompatible receiver'); return x; }
  function b64Alphabet(options) {
    var a = options.alphabet;
    if (a === undefined) return 'base64';
    if (a !== 'base64' && a !== 'base64url') throw new TypeError('The alphabet must be "base64" or "base64url"');
    return a;
  }
  function b64Last(options) {
    var h = options.lastChunkHandling;
    if (h === undefined) return 'loose';
    if (h !== 'loose' && h !== 'strict' && h !== 'stop-before-partial') throw new TypeError('lastChunkHandling must be "loose", "strict" or "stop-before-partial"');
    return h;
  }
  function b64Options(options) { if (!isObj(options)) throw new TypeError('The options must be an object'); return options; }
  function b64Skip(s, i) {
    for (; i < s.length; i++) { var c = s.charCodeAt(i); if (c !== 9 && c !== 10 && c !== 12 && c !== 13 && c !== 32) break; }
    return i;
  }
  // The bytes of a chunk of 2 to 4 characters; false when STRICT and the bits a short chunk leaves over are not zero.
  function b64Chunk(chunk, strict, bytes) {
    var n = chunk.length, v = 0;
    for (var k = 0; k < 4; k++) v = v * 64 + (k < n ? b64Std.indexOf(chunk[k]) : 0);
    var b0 = (v >> 16) & 255, b1 = (v >> 8) & 255, b2 = v & 255;
    if (n === 2) { if (strict && b1 !== 0) return false; bytes.push(b0); }
    else if (n === 3) { if (strict && b2 !== 0) return false; bytes.push(b0, b1); }
    else bytes.push(b0, b1, b2);
    return true;
  }
  // -> { read, bytes, error }: what was decoded before an error is kept (setFromBase64 writes it and then throws).
  function b64Decode(string, alphabet, last, maxLength) {
    var bytes = [], read = 0, chunk = '', index = 0, length = string.length;
    function done(r, error) { return { read: r, bytes: bytes, error: error }; }
    if (maxLength === 0) return done(0, false);
    for (;;) {
      index = b64Skip(string, index);
      if (index === length) {
        if (chunk.length > 0) {
          if (last === 'stop-before-partial') return done(read, false);
          if (last === 'strict' || chunk.length === 1) return done(read, true);
          b64Chunk(chunk, false, bytes);
        }
        return done(length, false);
      }
      var c = string[index++];
      if (c === '=') {
        if (chunk.length < 2) return done(read, true);
        index = b64Skip(string, index);
        if (chunk.length === 2) {
          if (index === length) return done(read, last !== 'stop-before-partial');
          if (string[index] === '=') index = b64Skip(string, index + 1);
        }
        if (index < length) return done(read, true);
        if (!b64Chunk(chunk, last === 'strict', bytes)) return done(read, true);
        return done(length, false);
      }
      if (alphabet === 'base64url') {
        if (c === '+' || c === '/') return done(read, true);
        if (c === '-') c = '+'; else if (c === '_') c = '/';
      }
      if (c.length !== 1 || b64Std.indexOf(c) < 0) return done(read, true);
      var remaining = maxLength - bytes.length;
      if ((remaining === 1 && chunk.length === 2) || (remaining === 2 && chunk.length === 3)) return done(read, false);
      chunk += c;
      if (chunk.length === 4) {
        b64Chunk(chunk, false, bytes);
        chunk = '';
        read = index;
        if (bytes.length === maxLength) return done(read, false);
      }
    }
  }
  function hexValue(c) { return c >= 48 && c <= 57 ? c - 48 : c >= 97 && c <= 102 ? c - 87 : c >= 65 && c <= 70 ? c - 55 : -1; }
  function hexDecode(string, maxLength) {
    var length = string.length, bytes = [], read = 0;
    if (length % 2 !== 0) return { read: 0, bytes: bytes, error: true };
    while (read < length && bytes.length < maxLength) {
      var hi = hexValue(string.charCodeAt(read)), lo = hexValue(string.charCodeAt(read + 1));
      if (hi < 0 || lo < 0) return { read: read, bytes: bytes, error: true };
      read += 2;
      bytes.push(hi * 16 + lo);
    }
    return { read: read, bytes: bytes, error: false };
  }
  function u8Of(bytes) { var r = new U8(bytes.length); for (var i = 0; i < bytes.length; i++) r[i] = bytes[i]; return r; }
  def(U8, 'fromBase64', function fromBase64(string, options = undefined) {
    if (typeof string !== 'string') throw new TypeError('Uint8Array.fromBase64 takes a string');
    var alphabet = 'base64', last = 'loose';
    if (options !== undefined) { b64Options(options); alphabet = b64Alphabet(options); last = b64Last(options); }
    var r = b64Decode(string, alphabet, last, Infinity);
    if (r.error) throw new SyntaxError('The string is not valid base64');
    return u8Of(r.bytes);
  });
  def(U8.prototype, 'setFromBase64', function setFromBase64(string, options = undefined) {
    u8This(this, 'setFromBase64');
    if (G.taInfo(this)[4]) throw new TypeError('The buffer of the typed array is immutable');
    if (typeof string !== 'string') throw new TypeError('Uint8Array.prototype.setFromBase64 takes a string');
    var alphabet = 'base64', last = 'loose';
    if (options !== undefined) { b64Options(options); alphabet = b64Alphabet(options); last = b64Last(options); }
    var r = b64Decode(string, alphabet, last, taLen(this));
    for (var i = 0; i < r.bytes.length; i++) this[i] = r.bytes[i];
    if (r.error) throw new SyntaxError('The string is not valid base64');
    return { read: r.read, written: r.bytes.length };
  });
  def(U8.prototype, 'toBase64', function toBase64(options = undefined) {
    u8This(this, 'toBase64');
    var alphabet = 'base64', omit = false;
    if (options !== undefined) { b64Options(options); alphabet = b64Alphabet(options); omit = !!options.omitPadding; }
    var n = taLen(this), chars = alphabet === 'base64' ? b64Std : b64Url, out = [], i = 0, v;
    for (; i + 2 < n; i += 3) {
      v = this[i] << 16 | this[i + 1] << 8 | this[i + 2];
      out.push(chars[v >> 18], chars[(v >> 12) & 63], chars[(v >> 6) & 63], chars[v & 63]);
    }
    if (n - i === 1) {
      v = this[i] << 16;
      out.push(chars[v >> 18], chars[(v >> 12) & 63], omit ? '' : '==');
    } else if (n - i === 2) {
      v = this[i] << 16 | this[i + 1] << 8;
      out.push(chars[v >> 18], chars[(v >> 12) & 63], chars[(v >> 6) & 63], omit ? '' : '=');
    }
    return out.join('');
  });
  def(U8, 'fromHex', function fromHex(string) {
    if (typeof string !== 'string') throw new TypeError('Uint8Array.fromHex takes a string');
    var r = hexDecode(string, Infinity);
    if (r.error) throw new SyntaxError('The string is not valid hex');
    return u8Of(r.bytes);
  });
  def(U8.prototype, 'setFromHex', function setFromHex(string) {
    u8This(this, 'setFromHex');
    if (G.taInfo(this)[4]) throw new TypeError('The buffer of the typed array is immutable');
    if (typeof string !== 'string') throw new TypeError('Uint8Array.prototype.setFromHex takes a string');
    var r = hexDecode(string, taLen(this));
    for (var i = 0; i < r.bytes.length; i++) this[i] = r.bytes[i];
    if (r.error) throw new SyntaxError('The string is not valid hex');
    return { read: r.read, written: r.bytes.length };
  });
  def(U8.prototype, 'toHex', function toHex() {
    u8This(this, 'toHex');
    var n = taLen(this), out = [];
    for (var i = 0; i < n; i++) { var b = this[i]; out.push(hexDigits[b >> 4], hexDigits[b & 15]); }
    return out.join('');
  });
}))JS";

// ---- ShadowRealm: only primitives and wrapped functions cross between the realms ----

// The last exception, thrown in another realm, as a TypeError of the running one.
static bool shadow_failed(StateImpl& I) {
  Result r = I.error_result();
  return I.throw_type("In a ShadowRealm: %s%s%s", r.exc_type.c_str(), r.exc_type.empty() ? "" : ": ", r.message.c_str());
}

static bool shadow_wrap(StateImpl& I, Value v, Value& out);

FN(shadow_call) {
  StateImpl& I = *S.I;
  Value target = static_cast<Function*>(data)->bound_args[0], thisv, r;
  int to = I.realm_of(as_obj(target));
  if (to < 0) return S.error("TypeError", "Cannot call a proxy that has been revoked");
  std::vector<Value> args(a.argc);
  bool ok = true;
  {
    StateImpl::KeepRealm keep(I);
    I.enter_realm(to);
    for (int i = 0; ok && i < a.argc; i++) ok = shadow_wrap(I, a.argv[i], args[i]);
    ok = ok && shadow_wrap(I, a.this_val, thisv) && I.call(target, thisv, args.data(), a.argc, r);
  }
  if (!ok) TRY(shadow_failed(I));
  TRY(shadow_wrap(I, r, r));
  return NRes::ret(r);
}

// GetWrappedValue: V as code of the running realm may have it.
static bool shadow_wrap(StateImpl& I, Value v, Value& out) {
  out = v;
  if (v.t != T_OBJ) return true;
  if (!I.is_callable(v)) return I.throw_type("An object cannot cross the boundary of a ShadowRealm: %s", I.inspect(v, 0).c_str());
  Value len, name, probe;
  double n = 0;
  int own = I.get_own(as_obj(v), I.key_atom(I.a_length), probe);
  if (own < 0 || (own && !I.get(v, I.a_length, len)) || !I.get(v, I.a_name, name)) return shadow_failed(I);
  if (len.t == T_NUM && len.n > 0) n = std::floor(len.n);
  Function* f = I.new_native("", shadow_call, 0);
  f->data = f;
  f->bound_args.push_back(v);
  f->materialized = true;
  I.add_prop(f, I.a_length, Value::number(n), P_CONFIG);
  I.add_prop(f, I.a_name, name.t == T_STR ? name : sv(I.a_empty), P_CONFIG);
  out = ov(f);
  return true;
}

FN(shadow_new) {
  if (S.I->realms.size() >= 0xffff) return S.error("RangeError", "Too many realms");
  return NRes::ret(Value::number(S.I->new_realm()));
}

FN(shadow_eval) {
  StateImpl& I = *S.I;
  Value r;
  bool ok;
  FuncProto* p = I.compile(utf16_to_utf8(as_str(a[1])->s), "<ShadowRealm>", true);  // its SyntaxError is the caller's
  if (!p) return NRes::err();
  {
    StateImpl::KeepRealm keep(I);
    I.enter_realm(static_cast<int>(a[0].n));
    ok = I.call(ov(I.new_closure(p)), ov(I.global), nullptr, 0, r);
  }
  if (!ok) TRY(shadow_failed(I));
  TRY(shadow_wrap(I, r, r));
  return NRes::ret(r);
}

FN(shadow_load) {
  StateImpl& I = *S.I;
  Value args[4] = {a[1], Value(), a[2], a[3]}, ignored;
  for (Frame* f = I.fp; f > I.frames; f--)
    if (f->code && !f->code->builtin && f->code->referrer) {
      args[1] = S.str(*f->code->referrer);
      break;
    }
  StateImpl::KeepRealm keep(I);
  I.enter_realm(static_cast<int>(a[0].n));
  TRY(I.call(I.get_data(I.generics, I.intern_ascii("srImport")), Value(), args, 4, ignored));
  return NRes::ret();
}

void StateImpl::init_lib() {
  struct {
    Str** slot;
    const char* text;
  } names[] = {{&a_length, "length"},         {&a_prototype, "prototype"},       {&a_constructor, "constructor"}, {&a_name, "name"},
               {&a_message, "message"},       {&a_stack, "stack"},               {&a_toString, "toString"},       {&a_valueOf, "valueOf"},
               {&a_next, "next"},             {&a_done, "done"},                 {&a_value, "value"},             {&a_get, "get"},
               {&a_set, "set"},               {&a_enumerable, "enumerable"},     {&a_configurable, "configurable"}, {&a_writable, "writable"},
               {&a_empty, ""},                {&a_undefined, "undefined"},       {&a_null, "null"},               {&a_true, "true"},
               {&a_false, "false"},           {&a_object, "object"},             {&a_function, "function"},       {&a_number, "number"},
               {&a_string, "string"},         {&a_boolean, "boolean"},           {&a_symbol, "symbol"},           {&a_callee, "callee"},
               {&a_toJSON, "toJSON"},         {&a_proto, "__proto__"},           {&a_index, "index"},             {&a_lastIndex, "lastIndex"},     {&a_groups, "groups"},             {&a_input, "input"},
               {&a_cause, "cause"},           {&a_join, "join"}};
  for (auto& n : names) {
    *n.slot = intern_ascii(n.text);
    perm.push_back(*n.slot);
  }
  a_caller = intern_ascii("caller");
  a_arguments = intern_ascii("arguments");
  perm.push_back(a_caller);
  perm.push_back(a_arguments);
  if (!sym_stack) {  // the symbols are every realm's
  sym_stack = new_symbol(a_stack);
  sym_stack->priv = true;
  perm.push_back(sym_stack);
  sym_rawjson = new_symbol(intern_ascii("rawJSON"));
  sym_rawjson->priv = true;
  perm.push_back(sym_rawjson);
  struct {
    Symbol** slot;
    const char* text;
  } symbols[] = {{&sym_iterator, "Symbol.iterator"},       {&sym_asyncIterator, "Symbol.asyncIterator"}, {&sym_hasInstance, "Symbol.hasInstance"},
                 {&sym_toPrimitive, "Symbol.toPrimitive"}, {&sym_toStringTag, "Symbol.toStringTag"},     {&sym_species, "Symbol.species"},
                 {&sym_isConcatSpreadable, "Symbol.isConcatSpreadable"}, {&sym_unscopables, "Symbol.unscopables"}};
  for (auto& y : symbols) {
    *y.slot = new_symbol(intern_ascii(y.text));
    perm.push_back(*y.slot);
  }
  }

  object_proto = new_object(nullptr);
  Function* fproto = new_function(F_NATIVE);
  fproto->proto = object_proto;
  fproto->native = function_proto_fn;
  fproto->ctor = false;
  fproto->name = a_empty;
  function_proto = fproto;
  array_proto = new_array();
  array_proto->proto = object_proto;
  error_proto = new_object();
  map_proto = new_object();
  set_proto = new_object();
  iter_proto = new_object();
  map_iter_proto = new_object();
  set_iter_proto = new_object();
  string_iter_proto = new_object();
  global = new_object();
  lexicals = new_object(nullptr);
  auto num = [](std::intptr_t n) { return reinterpret_cast<void*>(n); };
  auto def = [&](Object* o, const char* name, NativeFn fn, int length, void* data = nullptr) {
    set_data(o, name, ov(new_native(name, fn, length, data)), P_WRITABLE | P_CONFIG);
  };
  set_data(global, "globalThis", ov(global));
  set_data(global, "NaN", Value::number(NAN), 0);
  set_data(global, "Infinity", Value::number(INFINITY), 0);
  set_data(global, "undefined", Value(), 0);

  Function* object = def_ctor(*this, "Object", object_ctor, 1, object_proto);
  def(object, "keys", object_keys, 1, num(0));
  def(object, "values", object_keys, 1, num(1));
  def(object, "entries", object_keys, 1, num(2));
  def(object, "assign", object_assign, 2);
  def(object, "create", object_create, 2);
  def(object, "defineProperty", object_defineProperty, 3);
  def(object, "defineProperties", object_defineProperties, 2);
  def(object, "getPrototypeOf", object_getPrototypeOf, 1);
  def(object, "setPrototypeOf", object_setPrototypeOf, 2);
  def(object, "getOwnPropertyNames", object_getOwnPropertyNames, 1);
  def(object, "getOwnPropertySymbols", object_getOwnPropertyNames, 1, num(1));
  def(object, "getOwnPropertyDescriptor", object_getOwnPropertyDescriptor, 2);
  def(object, "preventExtensions", object_freeze, 1, num(1));
  def(object, "seal", object_freeze, 1, num(2));
  def(object, "freeze", object_freeze, 1, num(3));
  def(object, "isExtensible", object_isFrozen, 1, num(0));
  def(object, "isSealed", object_isFrozen, 1, num(2));
  def(object, "isFrozen", object_isFrozen, 1, num(3));
  def(object, "is", object_is, 2);
  def(object, "hasOwn", object_hasOwn, 2);
  def(object_proto, "hasOwnProperty", object_hasOwnProperty, 1);
  def(object_proto, "propertyIsEnumerable", object_propertyIsEnumerable, 1);
  def(object_proto, "isPrototypeOf", object_isPrototypeOf, 1);
  def(object_proto, "toString", object_toString, 0);
  def(object_proto, "toLocaleString", object_toString, 0);
  def(object_proto, "valueOf", object_valueOf, 0);
  {
    Accessor* acc = new Accessor;
    link(acc, G_ACC);
    acc->get = ov(new_native("get __proto__", object_proto_get, 0));
    acc->set = ov(new_native("set __proto__", object_proto_set, 1));
    set_data(object_proto, a_proto, mk(T_OBJ, acc), P_ACCESSOR | P_CONFIG);
  }

  def_ctor(*this, "Function", function_ctor, 1, function_proto);
  def(function_proto, "call", fn_call, 1);
  def(function_proto, "apply", fn_apply, 2);
  def(function_proto, "bind", function_bind, 1);
  def(function_proto, "toString", function_toString, 0);

  Function* array = def_ctor(*this, "Array", array_ctor, 1, array_proto);
  array_fn = array;
  def(array, "isArray", array_isArray, 1);
  def(array_proto, "push", array_push, 1);
  def(array_proto, "pop", array_pop, 0);
  def(array_proto, "shift", array_shift, 0);
  def(array_proto, "unshift", array_unshift, 1);
  def(array_proto, "slice", array_slice, 2);
  def(array_proto, "splice", array_splice, 2);
  def(array_proto, "concat", array_concat, 1);
  def(array_proto, "join", array_join, 1);
  def(array_proto, "toString", array_join, 0);
  def(array_proto, "reverse", array_reverse, 0);
  def(array_proto, "indexOf", array_indexOf, 1, num(0));
  def(array_proto, "lastIndexOf", array_indexOf, 1, num(1));
  def(array_proto, "includes", array_indexOf, 1, num(2));
  def(array_proto, "fill", array_fill, 1);
  def(array_proto, "at", array_at, 1);
  def(array_proto, "keys", array_iter, 0, num(IW_KEYS));
  def(array_proto, "entries", array_iter, 0, num(IW_ENTRIES));
  Value values = ov(new_native("values", array_iter, 0, num(IW_VALUES)));
  array_values = values;
  perm.push_back(values.p);
  set_data(array_proto, "values", values);
  add_prop(array_proto, sym_iterator, values, P_WRITABLE | P_CONFIG);

  Object* iterator_proto = new_object();  // %IteratorPrototype%: the built-in iterators and the generators inherit it
  iter_proto->proto = iterator_proto;
  set_iter_proto->proto = map_iter_proto->proto = string_iter_proto->proto = iterator_proto;
  for (auto& p : {std::make_pair(iter_proto, "Array Iterator"), std::make_pair(map_iter_proto, "Map Iterator"), std::make_pair(set_iter_proto, "Set Iterator"), std::make_pair(string_iter_proto, "String Iterator")}) {
    def(p.first, "next", iter_next_fn, 0, p.first);
    add_prop(p.first, sym_toStringTag, sv(intern_ascii(p.second)), P_CONFIG);
  }
  add_prop(iterator_proto, sym_iterator, ov(new_native("[Symbol.iterator]", return_this, 0)), P_WRITABLE | P_CONFIG);

  const char* errors[] = {"Error", "TypeError", "RangeError", "ReferenceError", "SyntaxError", "EvalError", "URIError"};
  Function* error_ctor_fn = nullptr;
  for (const char* name : errors) {
    Object* proto = error_ctor_fn ? new_object(error_proto) : error_proto;
    Function* f = new_native(name, error_ctor, 1, proto);
    f->ctor = true;
    if (error_ctor_fn) f->proto = error_ctor_fn;
    else error_ctor_fn = f, def(f, "isError", error_isError, 1);
    set_data(f, a_prototype, ov(proto), 0);
    set_data(proto, a_constructor, ov(f), P_WRITABLE | P_CONFIG);
    set_data(proto, a_name, sv(intern_ascii(name)), P_WRITABLE | P_CONFIG);
    set_data(proto, a_message, sv(a_empty), P_WRITABLE | P_CONFIG);
    set_data(global, name, ov(f));
    error_protos.push_back({name, proto});
  }
  def(error_proto, "toString", error_toString, 0);

  Function* map = def_ctor(*this, "Map", map_ctor, 0, map_proto);
  (void)map;
  def(map_proto, "get", map_get, 1);
  def(map_proto, "set", map_set, 2);
  def(map_proto, "has", map_has, 1);
  def(map_proto, "delete", map_delete, 1);
  def(map_proto, "clear", map_clear, 0);
  def(map_proto, "keys", map_iter, 0, num(IW_KEYS));
  def(map_proto, "values", map_iter, 0, num(IW_VALUES));
  Value map_entries = ov(new_native("entries", map_iter, 0, num(IW_ENTRIES)));
  set_data(map_proto, "entries", map_entries);
  add_prop(map_proto, sym_iterator, map_entries, P_WRITABLE | P_CONFIG);
  Function* set = new_native("Set", map_ctor, 0, num(1));
  set->ctor = true;
  set_data(set, a_prototype, ov(set_proto), 0);
  set_data(set_proto, a_constructor, ov(set), P_WRITABLE | P_CONFIG);
  set_data(global, "Set", ov(set));
  def(set_proto, "add", set_add, 1);
  def(set_proto, "has", map_has, 1, num(1));
  def(set_proto, "delete", map_delete, 1, num(1));
  def(set_proto, "clear", map_clear, 0, num(1));
  def(set_proto, "entries", map_iter, 0, num(IW_ENTRIES | 8));
  Value set_values = ov(new_native("values", map_iter, 0, num(IW_VALUES | 8)));
  set_data(set_proto, "values", set_values);
  set_data(set_proto, "keys", set_values);
  add_prop(set_proto, sym_iterator, set_values, P_WRITABLE | P_CONFIG);
  for (Object* p : {map_proto, set_proto}) {
    Accessor* acc = new Accessor;
    link(acc, G_ACC);
    acc->get = ov(new_native("get size", map_size, 0, p == set_proto ? num(1) : nullptr));
    set_data(p, intern_ascii("size"), mk(T_OBJ, acc), P_ACCESSOR | P_CONFIG);
  }

  generics = new_object(nullptr);
  init_lib_text(*this);

  Function* symbol = def_ctor(*this, "Symbol", symbol_ctor, 0, symbol_proto);
  set_data(symbol, "iterator", mk(T_SYM, sym_iterator), 0);

  Object* console = new_object();
  set_data(global, "console", ov(console));
  for (const char* name : {"log", "info", "debug"}) def(console, name, console_log, 0);
  for (const char* name : {"error", "warn"}) def(console, name, console_log, 0, num(1));
  def(global, "print", console_log, 0);
  eval_fn = new_native("eval", global_eval, 1);
  set_data(global, "eval", ov(eval_fn));
  init_lib_date(*this);

  init_lib_more(*this);
  // Whether x is the Array of another realm: a result made here from an array of there is this realm's.
  set_data(generics, "waiter", ov(new_native("waiter", [](State& S, const CallArgs& a, void*) {
    double now = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
    S.I->waiters.push_back({a[0], a[1], a[2].n, now + a[3].n});
    return NRes::ret();
  }, 4)));
  set_data(generics, "wake", ov(new_native("wake", [](State& S, const CallArgs& a, void*) {
    StateImpl& I = *S.I;
    double woken = 0;
    for (std::size_t i = 0; i < I.waiters.size() && woken < a[2].n;) {
      if (I.waiters[i].buffer.p != a[0].p || I.waiters[i].at != a[1].n) {
        i++;
        continue;
      }
      TRY(I.settle_waiter(i, "ok"));
      woken++;
    }
    return NRes::ret(Value::number(woken));
  }, 3)));
  set_data(generics, "rawArray", ov(new_native("rawArray", [](State&, const CallArgs& a, void*) {  // an array, and no proxy of one
    return NRes::ret(Value::boolean(a[0].t == T_OBJ && as_obj(a[0])->cls == C_ARRAY));
  }, 1)));
  set_data(generics, "foreignArray", ov(new_native("foreignArray", [](State& S, const CallArgs& a, void*) {
    return NRes::ret(Value::boolean(S.I->foreign_array(a[0])));
  }, 1)));
  set_data(generics, "sortPlain", ov(new_native("sortPlain", sort_plain, 2)));
  set_data(generics, "srNew", ov(new_native("srNew", shadow_new, 0)));
  set_data(generics, "srEval", ov(new_native("srEval", shadow_eval, 2)));
  set_data(generics, "srLoad", ov(new_native("srLoad", shadow_load, 4)));
  set_data(generics, "srWrap", ov(new_native("srWrap", [](State& S, const CallArgs& a, void*) {
    Value r;
    return shadow_wrap(*S.I, a[0], r) ? NRes::ret(r) : NRes::err();
  }, 1)));
  set_data(generics, "errorStackGet", ov(new_native("get stack", error_stack_get, 0)));
  // What kind of wrapper object x is ('number', 'string', 'boolean', 'bigint'), and the primitive in it.
  set_data(generics, "boxed", ov(new_native("boxed", [](State& S, const CallArgs& a, void*) {
    const char* kind = nullptr;
    if (a[0].t == T_OBJ) switch (as_obj(a[0])->cls) {
      case C_NUMBER: kind = "number"; break;
      case C_STRING: kind = "string"; break;
      case C_BOOLEAN: kind = "boolean"; break;
      case C_BIGINT: kind = "bigint"; break;
      default: break;
    }
    return NRes::ret(kind ? sv(S.I->intern_ascii(kind)) : Value());
  }, 1)));
  set_data(generics, "unbox", ov(new_native("unbox", [](State&, const CallArgs& a, void*) { return NRes::ret(static_cast<Wrapper*>(as_obj(a[0]))->prim); }, 1)));
  set_data(generics, "makeError", ov(new_native("makeError", make_error_fn, 4)));
  set_data(generics, "protoIndexed", ov(new_native("protoIndexed", [](State& S, const CallArgs&, void*) { return NRes::ret(Value::boolean(S.I->proto_indexed())); }, 0)));
  set_data(generics, "isConstructor", ov(new_native("isConstructor", is_constructor_fn, 1)));
  // THROWER: one frozen function; Function.prototype's caller and arguments are accessors made of it.
  thrower = new_native("", [](State& S, const CallArgs&, void*) { return S.error("TypeError", "'caller', 'callee' and 'arguments' may not be accessed on strict mode functions or their arguments objects"); }, 0);
  materialize(thrower);
  for (Prop& tp : thrower->props) tp.flags = 0;
  thrower->extensible = false;
  perm.push_back(thrower);
  thrower_acc = new Accessor;
  link(thrower_acc, G_ACC);
  thrower_acc->get = thrower_acc->set = ov(thrower);
  perm.push_back(thrower_acc);
  for (Str* restricted : {a_caller, a_arguments}) {
    Accessor* acc = new Accessor;
    link(acc, G_ACC);
    acc->get = acc->set = ov(thrower);
    add_prop(function_proto, restricted, mk(T_OBJ, acc), P_ACCESSOR | P_CONFIG);
  }
  init_lib_regex(*this);
  init_lib_typed(*this);
  Value installer, ignored;
  generator_proto = new_object(iter_proto->proto);
  set_data(generics, "IteratorPrototype", ov(iter_proto->proto));
  def(generator_proto, "next", gen_resume, 1, num(0));
  def(generator_proto, "throw", gen_resume, 1, num(1));
  def(generator_proto, "return", gen_resume, 1, num(2));
  add_prop(generator_proto, sym_toStringTag, sv(intern_ascii("Generator")), P_CONFIG);
  async_generator_proto = new_object(new_object());  // over %AsyncIteratorPrototype%
  set_data(generics, "AsyncIteratorPrototype", ov(async_generator_proto->proto));
  def(async_generator_proto, "next", agen_method, 1, num(0));
  def(async_generator_proto, "throw", agen_method, 1, num(1));
  def(async_generator_proto, "return", agen_method, 1, num(2));
  add_prop(async_generator_proto->proto, sym_asyncIterator, ov(new_native("[Symbol.asyncIterator]", return_this, 0)), P_WRITABLE | P_CONFIG);
  add_prop(async_generator_proto, sym_toStringTag, sv(intern_ascii("AsyncGenerator")), P_CONFIG);
  // GeneratorFunction, AsyncFunction and AsyncGeneratorFunction: no globals, reached through their functions.
  struct {
    const char* name;
    int kind;
    Object* instances;  // what the functions' own `prototype` objects inherit from
    Object** slot;
  } function_kinds[] = {{"GeneratorFunction", 1, generator_proto, &generator_function_proto},
                        {"AsyncFunction", 2, nullptr, &async_function_proto},
                        {"AsyncGeneratorFunction", 3, async_generator_proto, &async_generator_function_proto}};
  for (auto& fk : function_kinds) {
    Object* fp = new_object(function_proto);
    Function* ctor = new_native(fk.name, function_ctor, 1, num(fk.kind));
    ctor->ctor = true;
    ctor->proto = as_obj(get_data(global, intern_ascii("Function")));
    add_prop(ctor, a_prototype, ov(fp), 0);
    add_prop(fp, a_constructor, ov(ctor), P_CONFIG);
    add_prop(fp, sym_toStringTag, sv(intern_ascii(fk.name)), P_CONFIG);
    if (fk.instances) {
      add_prop(fp, a_prototype, ov(fk.instances), P_CONFIG);
      add_prop(fk.instances, a_constructor, ov(fp), P_CONFIG);
    }
    perm.push_back(fp);
    *fk.slot = fp;
  }
  std::vector<Value> prelude_args{ov(new_native("def", prelude_def, 3)), ov(generics), ov(new_native("enqueue", prelude_enqueue, 1))};
  // The built-ins the prelude uses by name are its parameters: a program that replaces the global does not change it.
  for (const char* name : {"Object", "Array", "String", "Number", "Boolean", "Symbol", "Math", "JSON", "Reflect", "Map", "Set", "RegExp", "Date", "Function", "Error", "TypeError", "RangeError", "SyntaxError"})
    prelude_args.push_back(get_data(global, intern_ascii(name)));
  init_lib_proxy(*this);
  init_lib_bigint(*this);
  init_lib_module(*this);
  compiling_prelude = true;
  next_priv = 0;
  bool installed = run_source(*this, kPrelude, "<prelude>", installer) && call(installer, Value(), prelude_args.data(), static_cast<int>(prelude_args.size()), ignored);
  compiling_prelude = false;
  if (!installed) {
    Result r = error_result();
    fprintf(stderr, "nfcast-js: the prelude failed: %s: %s\n%s\n", r.exc_type.c_str(), r.message.c_str(), r.stack.c_str());
    abort();
  }
}

}  // namespace js
}  // namespace nfcast
