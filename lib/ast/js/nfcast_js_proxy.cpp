// nfcast-js: Proxy. A proxy is a Function object (callable when its target is) whose `home` is the target and
// `bound_this` the handler, both gone once revoked; the object model asks here wherever `is_proxy` is set. The traps
// and their invariants are the prelude's px* helpers (nfcast_js_lib.cpp), called with the target and the handler.
#include "nfcast_js_impl.hpp"

namespace nfcast {
namespace js {

bool StateImpl::px_call(Object* o, const char* helper, const Value* extra, int n, Value& out) {
  Function* p = static_cast<Function*>(o);
  if (!p->home) return throw_type("Cannot perform '%s' on a proxy that has been revoked", helper + 2);
  Value args[6] = {ov(p->home), p->bound_this};
  for (int i = 0; i < n && i < 4; i++) args[2 + i] = extra[i];
  return call(get_data(generics, intern_ascii(helper)), Value(), args, n + 2, out);
}

bool StateImpl::proxy_live(Object* o) { return static_cast<Function*>(o)->home || throw_type("Cannot use a proxy that has been revoked"); }

// The descriptor object a trap or Reflect.getOwnPropertyDescriptor gave, as get_own reports a property.
int StateImpl::px_get_own(Object* o, const Key& k, Value& out, std::uint8_t* flags) {
  Value kv = key_value(k), d, e, c;
  if (!px_call(o, "pxGetOwn", &kv, 1, d)) return -1;
  if (d.t != T_OBJ) return 0;
  if (!get(d, a_enumerable, e) || !get(d, a_configurable, c)) return -1;
  std::uint8_t fl = (truthy(e) ? P_ENUM : 0) | (truthy(c) ? P_CONFIG : 0);
  Value probe;
  if (get_own(as_obj(d), key_atom(a_get), probe) || get_own(as_obj(d), key_atom(a_set), probe)) {
    Accessor* acc = new Accessor;
    link(acc, G_ACC);
    out = mk(T_OBJ, acc);  // rooted by the caller's slot before the reads below can collect
    if (!get(d, a_get, acc->get) || !get(d, a_set, acc->set)) return -1;
    if (flags) *flags = fl | P_ACCESSOR;
    return 2;
  }
  Value w;
  if (!get(d, a_writable, w) || !get(d, a_value, out)) return -1;
  if (flags) *flags = fl | (truthy(w) ? P_WRITABLE : 0);
  return 1;
}

bool StateImpl::get_proto(Object* o, Object*& out) {
  if (!o->is_proxy) {
    out = o->proto;
    return true;
  }
  Value r;
  if (!px_call(o, "pxGetProto", nullptr, 0, r)) return false;
  out = r.t == T_OBJ ? as_obj(r) : nullptr;
  return true;
}

bool StateImpl::is_array_deep(Value v, bool& out) {
  out = false;
  if (v.t != T_OBJ) return true;
  Object* o = as_obj(v);
  while (o->is_proxy) {
    o = static_cast<Function*>(o)->home;
    if (!o) return throw_type("Cannot perform 'IsArray' on a proxy that has been revoked");
  }
  out = o->cls == C_ARRAY;
  return true;
}

static NRes proxy_native(State& S, const CallArgs& a, void* data) {
  StateImpl& I = *S.I;
  Array* args = I.new_array();
  args->elems.assign(a.argv, a.argv + a.argc);
  Value extra[2], r;
  if (a.is_construct()) {
    extra[0] = ov(args);
    extra[1] = a.new_target;
    if (!I.px_call(static_cast<Object*>(data), "pxConstruct", extra, 2, r)) return NRes::err();
  } else {
    extra[0] = a.this_val;
    extra[1] = ov(args);
    if (!I.px_call(static_cast<Object*>(data), "pxApply", extra, 2, r)) return NRes::err();
  }
  return NRes::ret(r);
}

static bool constructor(StateImpl& I, Object* o) {
  if (o->cls != C_FUNCTION) return false;
  Function* f = static_cast<Function*>(o);
  while (f->fkind == F_BOUND) f = f->target;
  return f->fkind == F_NATIVE ? f->ctor : f->fkind != F_ARROW && f->fkind != F_METHOD && !(f->code && (f->code->is_generator || f->code->is_async));
}

static NRes proxy_ctor(State& S, const CallArgs& a, void*) {
  StateImpl& I = *S.I;
  if (!a.is_construct()) return S.error("TypeError", "Constructor Proxy requires 'new'");
  if (a[0].t != T_OBJ || a[1].t != T_OBJ) return S.error("TypeError", "Cannot create proxy with a non-object as target or handler");
  Function* p = I.new_function(F_NATIVE);
  p->is_proxy = true;
  p->materialized = true;
  p->proto = nullptr;
  p->home = as_obj(a[0]);
  p->bound_this = a[1];
  if (p->home->cls == C_FUNCTION) {
    p->native = proxy_native;
    p->data = p;
    p->ctor = constructor(I, p->home);
  } else {
    p->cls = C_PROXY;
  }
  return NRes::ret(ov(p));
}

static NRes proxy_revoke(State& S, const CallArgs& a, void*) {
  if (a[0].t == T_OBJ && as_obj(a[0])->is_proxy) {
    Function* p = static_cast<Function*>(as_obj(a[0]));
    p->home = nullptr;
    p->bound_this = Value();
  }
  (void)S;
  return NRes::ret();
}

void init_lib_proxy(StateImpl& I) {
  Function* ctor = I.new_native("Proxy", proxy_ctor, 2);
  ctor->ctor = true;
  I.proxy_fn = ctor;
  I.set_data(I.global, "Proxy", ov(ctor));
  I.set_data(I.generics, "pxRevoke", ov(I.new_native("revoke", proxy_revoke, 1)));
}

}  // namespace js
}  // namespace nfcast
