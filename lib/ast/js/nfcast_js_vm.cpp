// nfcast-js: the evaluator (docs/notes/nfcast-js.md). One loop runs the top frame; a JavaScript call pushes a frame and the
// loop goes on in it, so JavaScript never recurses on the C stack. Only JavaScript called from C (a native calling back, a
// getter or toString reached from inside a helper) nests a run().
#include <chrono>
#include <algorithm>

#include "nfcast_js_aot.hpp"

namespace nfcast {
namespace js {

void StateImpl::ensure_stack() {
  if (stack) return;
  std::size_t n = S.stack_slots < 1024 ? 1024 : S.stack_slots;
  stack = new Value[n];
  stack_end = stack + n;
  sp = stack;
  std::size_t nf = static_cast<std::size_t>(S.max_depth < 16 ? 16 : S.max_depth) + 2;
  frames = new Frame[nf];
  frames_end = frames + nf;
  fp = frames;
}

static bool stack_overflow(StateImpl& I) { return I.throw_error("RangeError", "Maximum call stack size exceeded"); }

void StateImpl::enter_realm(int to) {
  if (to == realm) return;
  Intrinsics& now = *this;
  *realms[realm] = std::move(now);
  now = std::move(*realms[to]);
  realm = to;
}

int StateImpl::new_realm() {
  KeepRealm keep(*this);
  if (realms.empty()) {  // from here on every call goes the way that looks at the realm
    realms.emplace_back(new Intrinsics);
    for (std::size_t i = 0; i < nobjs; i++)
      if (GcObj* o = heap[i]; o->gk == G_CODE) {
        static_cast<FuncProto*>(o)->plain = false;
        static_cast<FuncProto*>(o)->direct = nullptr;  // aot_call too
      }
  }
  int n = static_cast<int>(realms.size());
  realms.emplace_back(new Intrinsics);
  enter_realm(n);
  run_depth++;  // no collection while the built-ins are half made
  init_lib();
  run_depth--;
  return n;
}

bool StateImpl::foreign_array(Value v) {
  if (realms.empty() || v.t != T_OBJ) return false;
  int r = realm_of(as_obj(v));
  return r >= 0 && r != realm && realms[r]->array_fn == v.p;
}

int StateImpl::realm_of(Object* o) {
  while (o && o->cls == C_FUNCTION) {
    Function* f = static_cast<Function*>(o);
    if (f->fkind == F_BOUND) o = f->target;
    else if (f->is_proxy) o = f->home;
    else return f->realm;
  }
  return o ? realm : -1;
}

Object* StateImpl::counterpart(Object* o, int r) {
  if (r == realm || r < 0 || !o) return o;
  Intrinsics& to = *realms[r];
  std::vector<Object*> mine, theirs;
  each_object([&](Object* x) { mine.push_back(x); });
  to.each_object([&](Object* x) { theirs.push_back(x); });
  for (std::size_t i = 0; i < mine.size() && i < theirs.size(); i++)
    if (mine[i] == o) return theirs[i];
  if (get_data(generics, intern_ascii("IteratorPrototype")).p == o) return as_obj(get_data(to.generics, intern_ascii("IteratorPrototype")));
  Value c = get_data(o, a_constructor);  // a class of the prelude: the other realm's global of that name
  if (c.t == T_OBJ && as_obj(c)->cls == C_FUNCTION && static_cast<Function*>(as_obj(c))->name) {
    c = get_data(to.global, static_cast<Function*>(as_obj(c))->name);
    if (c.t == T_OBJ && (c = get_data(as_obj(c), a_prototype)).t == T_OBJ) return as_obj(c);
  }
  return o;
}

bool StateImpl::call(Value fn, Value thisv, const Value* args, int n, Value& out) {
  ensure_stack();
  CEntry entry(*this);
  KeepRealm keep(*this);
  has_exc = false;
  if (!is_callable(fn)) return throw_type("%s is not a function", inspect(fn, 1).c_str());
  if (sp + n + 10 > stack_end || c_stack_low()) return stack_overflow(*this);
  Value* save = sp;
  *sp++ = fn;
  *sp++ = thisv;
  for (int i = 0; i < n; i++) *sp++ = args[i];
  Frame* before = fp;
  if (!do_call(n, R_NORMAL, false, Value()) && fp == before) {
    sp = save;
    return false;
  }
  if (fp != before) {
    fp->entry = true;
    if (!run()) {
      sp = save;
      return false;
    }
  }
  out = sp[-1];
  sp = save;
  return true;
}

bool StateImpl::construct(Value fn, const Value* args, int n, Value& out, Value new_target) {
  ensure_stack();
  CEntry entry(*this);
  KeepRealm keep(*this);
  if (!is_callable(fn)) return throw_type("%s is not a constructor", inspect(fn, 1).c_str());
  if (sp + n + 10 > stack_end || c_stack_low()) return stack_overflow(*this);
  Value* save = sp;
  *sp++ = fn;
  *sp++ = Value();
  for (int i = 0; i < n; i++) *sp++ = args[i];
  Frame* before = fp;
  if (!do_call(n, R_NORMAL, true, new_target.is_uninit() ? fn : new_target)) {
    sp = save;
    return false;
  }
  if (fp != before) {
    fp->entry = true;
    if (!run()) {
      sp = save;
      return false;
    }
  }
  out = sp[-1];
  sp = save;
  return true;
}

// Hands a for-of step's result object to the loop in the running frame: its value is pushed, or the loop is left.
static bool forof_deliver(StateImpl& I, Value r, int exit) {
  if (r.t != T_OBJ) return I.throw_type("Iterator result %s is not an object", I.inspect(r, 1).c_str());
  Value d, v;
  if (!I.get(r, I.a_done, d)) return false;
  if (I.truthy(d)) {
    I.fp->pc = I.fp->code->code.data() + exit;
    return true;
  }
  if (!I.get(r, I.a_value, v)) return false;
  *I.sp++ = v;
  return true;
}

static bool deliver(StateImpl& I, Value v, RetKind rk, int aux) {
  switch (rk) {
    case R_REALMS:
    case R_NORMAL: *I.sp++ = v; return true;
    case R_SUPER:
      I.fp->thisv = v;
      *I.sp++ = v;
      return true;
    case R_DISCARD: return true;
    default: return forof_deliver(I, v, aux);
  }
}

bool StateImpl::construct_result(Frame* f, Value& rv) {
  const FuncProto* p = f->code;
  if (rv.t != T_OBJ) {
    if (p->this_slot >= 0) {  // DERIVED_THIS
      if (!realms.empty() && f > frames && f[-1].fn) enter_realm(f[-1].fn->realm);  // the errors are the caller's
      if (!rv.is_undefined()) return throw_type("Derived constructors may only return object or undefined");
      Value at = f->base[p->this_slot];
      f->thisv = at.t == T_CELL ? static_cast<Cell*>(at.p)->v : at;
    }
    rv = f->thisv;
    if (rv.is_uninit())
      return throw_error("ReferenceError", "Must call super constructor in derived class before accessing 'this' or returning from derived constructor");
  }
  constructed(f);
  return true;
}

bool StateImpl::do_call(int nargs, RetKind rk, bool construct, Value new_target, int aux) {
  Value* argv = sp - nargs;
  Function* fn;
  for (;;) {
    Value fnv = argv[-2];
    if (!is_callable(fnv)) return throw_type("%s is not a %s", inspect(fnv, 1).c_str(), construct ? "constructor" : "function");
    fn = static_cast<Function*>(as_obj(fnv));
    if (fn->fkind != F_BOUND) break;
    int nb = static_cast<int>(fn->bound_args.size());
    if (sp + nb + 10 > stack_end) return stack_overflow(*this);
    for (int i = nargs - 1; i >= 0; i--) argv[i + nb] = argv[i];
    for (int i = 0; i < nb; i++) argv[i] = fn->bound_args[i];
    sp += nb;
    nargs += nb;
    if (!construct) argv[-1] = fn->bound_this;
    else if (new_target.t == T_OBJ && new_target.p == fn) new_target = ov(fn->target);
    argv[-2] = ov(fn->target);
  }
  if (fn->fkind == F_NATIVE && !construct && (fn->native == fn_call || fn->native == fn_apply)) {
    // f.call(t, ...) and f.apply(t, args) become the call of F itself, so they do not nest a run.
    bool apply = fn->native == fn_apply;
    Value target = argv[-1], t = nargs > 0 ? argv[0] : Value(), list = nargs > 1 ? argv[1] : Value();
    if (fn->realm != realm && (!is_callable(target) || (apply && !list.is_nullish() && list.t != T_OBJ))) {  // the errors are F.call's realm's
      KeepRealm keep(*this);
      enter_realm(fn->realm);
      return is_callable(target) ? throw_type("CreateListFromArrayLike called on non-object") : throw_type("%s is not a function", inspect(target, 1).c_str());
    }
    argv[-2] = target;
    argv[-1] = t;
    if (!apply) {
      for (int i = 1; i < nargs; i++) argv[i - 1] = argv[i];
      if (nargs > 0) nargs--, sp--;
    } else {
      sp = argv;
      nargs = 0;
      Array* plain = list.t == T_OBJ && (as_obj(list)->cls == C_ARRAY || as_obj(list)->cls == C_ARGUMENTS) ? static_cast<Array*>(as_obj(list)) : nullptr;
      if (plain && !plain->sparse && !plain->is_proxy && elems_exact(plain)) {
        if (sp + plain->elems.size() + 10 > stack_end) return stack_overflow(*this);
        for (const Value& e : plain->elems) *sp++ = e.is_uninit() ? Value() : e;
        nargs = static_cast<int>(plain->elems.size());
      } else if (!list.is_nullish()) {
        Values items;
        if (list.t == T_OBJ && (as_obj(list)->cls == C_ARRAY || as_obj(list)->cls == C_ARGUMENTS) && !static_cast<Array*>(as_obj(list))->sparse && elems_exact(static_cast<Array*>(as_obj(list)))) {
          // an array-like is read by index, never iterated
          for (Value& e : static_cast<Array*>(as_obj(list))->elems) items.push_back(e.is_uninit() ? Value() : e);
        } else if (list.t == T_OBJ) {
          Value lv;
          double len;
          if (!get(list, a_length, lv) || !to_integer(lv, len)) return false;
          for (double i = 0; i < len; i++) {
            Value e;
            if (get_prop(list, key_index(static_cast<std::uint32_t>(i)), e) < 0) return false;
            items.push_back(e);
          }
        } else {
          return throw_type("CreateListFromArrayLike called on non-object");
        }
        if (sp + items.size() + 10 > stack_end) return stack_overflow(*this);
        for (Value& e : items) *sp++ = e;
        nargs = static_cast<int>(items.size());
      }
    }
    return do_call(nargs, rk, false, Value(), aux);
  }
  if (fn->fkind == F_NATIVE && fn->native == gen_resume && !construct) {
    Value self = argv[-1], v = nargs > 0 ? argv[0] : Value();
    if (self.t != T_OBJ || as_obj(self)->cls != C_GENERATOR || static_cast<GenObj*>(as_obj(self))->is_async)
      return throw_type("%s method called on incompatible receiver %s", utf16_to_utf8(fn->name->s).c_str(), inspect(self, 1).c_str());
    sp = argv - 2;
    return resume_gen(static_cast<GenObj*>(as_obj(self)), static_cast<int>(reinterpret_cast<std::intptr_t>(fn->data)), v, rk, aux);
  }
  if (fn->fkind == F_NATIVE) {
    if (construct && !fn->ctor) return throw_type("%s is not a constructor", fn->name && !fn->name->s.empty() ? utf16_to_utf8(fn->name->s).c_str() : "function");
    KeepRealm keep(*this);
    if (fn->realm != realm && !fn->is_proxy) enter_realm(fn->realm);  // a proxy has no realm: its handler is called from the caller's
    if (c_stack_low()) return stack_overflow(*this);  // natives calling natives (a nested array's join) recurse on the C stack
    CallArgs a;
    a.this_val = construct ? Value() : argv[-1];
    a.argv = argv;
    a.argc = nargs;
    if (construct) a.new_target = new_target;
    run_depth++;  // what the native calls is a nested run: it does not collect, so the native's values need no rooting
    NRes r = fn->native(S, a, fn->data);
    run_depth--;
    if (r.k == NRes::Err) {
      if (!has_exc) throw_error("Error", "a native function failed without raising an error");
      return false;
    }
    has_exc = false;
    sp = argv - 2;
    return deliver(*this, r.v, rk, aux);
  }
  FuncProto* p = fn->code;
  std::uint8_t kind = fn->fkind;
  if (construct) {
    if (kind == F_ARROW || kind == F_METHOD || p->is_generator || p->is_async) return throw_type("%s is not a constructor", inspect(ov(fn), 1).c_str());
  }
  if (fn->realm != realm) enter_realm(fn->realm);  // the frame's, which `reload` keeps; an exception goes back to its handler's
  if (!construct && (kind == F_CLASS_BASE || kind == F_CLASS_DERIVED)) {
    return throw_type("Class constructor %s cannot be invoked without 'new'", fn->name ? utf16_to_utf8(fn->name->s).c_str() : "");
  }
  if (fp + 1 >= frames_end || fp - frames >= S.max_depth || argv + p->nlocals + p->max_stack + 12 > stack_end) return stack_overflow(*this);
  Value thisv;
  if (construct) {
    if (kind == F_CLASS_DERIVED) {
      thisv = Value::uninit();
    } else {
      Object* proto = object_proto;
      if (new_target.t == T_OBJ) {
        Value pv = get_data(as_obj(new_target), a_prototype);
        if (pv.t != T_OBJ) {
          if (!get(new_target, a_prototype, pv) || (pv.t != T_OBJ && as_obj(new_target)->is_proxy && !proxy_live(as_obj(new_target)))) return false;
          if (pv.t != T_OBJ) {
            if (p->builtin) pv = get_data(fn, a_prototype);  // a built-in class written in the prelude
            if (!realms.empty()) pv = ov(counterpart(pv.t == T_OBJ ? as_obj(pv) : object_proto, realm_of(as_obj(new_target))));
          }
        }
        if (pv.t == T_OBJ) proto = as_obj(pv);
      }
      int room = 0;
      if (new_target.t == T_OBJ && as_obj(new_target)->cls == C_FUNCTION)
        if (FuncProto* made_by = static_cast<Function*>(as_obj(new_target))->code) room = made_by->made;
      thisv = ov(new_object(proto, room));
    }
  } else if (kind == F_ARROW) {
    thisv = fn->bound_this;
    if (!fn->bound_args.empty()) new_target = fn->bound_args[0];  // new.target is the enclosing function's
  } else {
    thisv = argv[-1];
    if (!p->strict && thisv.t != T_OBJ) {  // sloppy code sees the global object, or the primitive boxed
      Object* boxed = global;
      if (!thisv.is_nullish() && !to_object(thisv, boxed)) return false;
      thisv = ov(boxed);
    }
  }
  Value args_obj, rest;
  if (p->args_slot >= 0) {
    std::size_t shared = p->mapped_params.empty() ? 0 : static_cast<std::size_t>(nargs < p->nparams ? nargs : p->nparams);
    Array* a;
    if (shared) {
      MapArgs* m = new MapArgs;
      link(m, G_OBJ);
      m->mapped = m->sparse = true;
      m->map.assign(shared, nullptr);
      a = m;
    } else {
      a = new_array(0);
    }
    a->cls = C_ARGUMENTS;
    a->proto = object_proto;
    a->elems.assign(argv, argv + nargs);
    a->props.reserve(3);
    add_prop(a, a_length, Value::number(nargs), P_WRITABLE | P_CONFIG);
    add_prop(a, sym_iterator, array_values, P_WRITABLE | P_CONFIG);
    // callee: the function in sloppy code, THROWER in strict code (and with a rest parameter)
    if (p->strict || p->unmapped) add_prop(a, a_callee, mk(T_OBJ, thrower_acc), P_ACCESSOR);
    else add_prop(a, a_callee, ov(fn), P_WRITABLE | P_CONFIG);
    args_obj = ov(a);
  }
  if (p->rest_slot >= 0) {
    Array* a = new_array(0);
    if (nargs > p->nparams) a->elems.assign(argv + p->nparams, argv + nargs);
    rest = ov(a);
  }
  for (int i = nargs < p->nparams ? nargs : p->nparams; i < p->nlocals; i++) argv[i] = Value();
  sp = argv + p->nlocals;
  if (p->args_slot >= 0) argv[p->args_slot] = args_obj;
  if (p->rest_slot >= 0) argv[p->rest_slot] = rest;
  if (p->self_slot >= 0) argv[p->self_slot] = ov(fn);
  for (int s : p->cellvars) {
    Cell* c = new Cell;
    link(c, G_CELL);
    c->v = argv[s];
    argv[s] = mk(T_CELL, c);
  }
  if (!p->mapped_params.empty() && as_obj(args_obj) && static_cast<Array*>(as_obj(args_obj))->mapped) {
    std::vector<Cell*>& map = static_cast<MapArgs*>(as_obj(args_obj))->map;
    for (int i : p->mapped_params)
      if (i < static_cast<int>(map.size())) map[i] = static_cast<Cell*>(argv[i].p);
  }
  Frame* f = ++fp;
  f->fn = fn;
  f->code = p;
  f->pc = p->code.data();
  f->base = argv;
  f->thisv = thisv;
  f->new_target = construct || kind == F_ARROW ? new_target : Value();
  f->rk = rk == R_NORMAL && !realms.empty() ? R_REALMS : rk;
  f->construct = construct;
  f->entry = f->is_gen = false;
  f->aux = aux;
  f->gen = nullptr;
  if (p->is_generator || p->is_async) {
    // The activation is not run now: it becomes a generator (or an async function's coroutine) holding the frame.
    GenObj* g = new GenObj;
    g->cls = C_GENERATOR;
    g->proto = generator_proto;
    link(g, G_OBJ);
    g->fn = fn;
    g->thisv = thisv;
    g->new_target = f->new_target;
    if (p->is_generator) {
      // The frame runs on through the parameters' defaults and patterns; GEN_START then hands the generator back.
      g->is_async = g->agen = p->is_async;
      if (g->agen) g->proto = async_generator_proto;
      g->state = G_RUNNING;
      f->gen = g;
      f->is_gen = true;
      return true;
    }
    g->stack.assign(argv - 2, sp);
    g->pc = 0;
    fp--;
    sp = argv - 2;
    // An async function: it runs now, up to its first await; the caller gets the promise of its result.
    g->is_async = true;
    *sp++ = ov(g);  // rooted while JavaScript runs below
    Value cap, promise;
    bool ok = call(get_data(generics, intern_ascii("promiseCap")), Value(), nullptr, 0, cap);
    if (ok) {
      Array* c = static_cast<Array*>(as_obj(cap));
      promise = c->elems[0];
      g->resolve = c->elems[1];
      g->reject = c->elems[2];
      *sp++ = promise;
      ok = async_step(g, 0, Value());
      sp--;
    }
    sp--;
    return ok && deliver(*this, promise, rk, aux);
  }
  return true;
}

Value StateImpl::iter_result(Value v, bool done) {
  Object* r = new_object();
  add_prop(r, a_value, v, P_DATA);
  add_prop(r, a_done, Value::boolean(done), P_DATA);
  return ov(r);
}

bool StateImpl::resume_gen(GenObj* g, int mode, Value v, RetKind rk, int aux) {
  if (g->state == G_RUNNING) return throw_type("Generator is already running");
  if (g->state == G_SUSPENDED && g->delegating && mode != 0) {
    auto inside = [&] {  // what the delegate throws is thrown at the yield*
      g->delegating = false;
      Value e = exc;
      has_exc = false;
      return resume_gen(g, 1, e, rk, aux);
    };
    // Suspended in yield*: throw() and return() go to the delegate first.
    Value it = g->stack.back(), m;
    if (it.t == T_OBJ && as_obj(it)->cls == C_ITER && static_cast<IterObj*>(as_obj(it))->mode == IT_USER) it = static_cast<IterObj*>(as_obj(it))->target;
    if (it.t == T_OBJ && as_obj(it)->cls != C_ITER) {
      if (!get(it, intern_ascii(mode == 1 ? "throw" : "return"), m)) return inside();
      if (!m.is_nullish()) {
        if (!is_callable(m)) {
          throw_type("The iterator's %s is not a function", mode == 1 ? "throw" : "return");
          return inside();
        }
        g->state = G_RUNNING;
        Value r, d, x;
        bool ok = call(m, it, &v, 1, r);
        g->state = G_SUSPENDED;
        if (ok && r.t != T_OBJ) ok = throw_type("Iterator result %s is not an object", inspect(r, 1).c_str());
        ok = ok && get(r, a_done, d);
        if (ok && !truthy(d) && !g->is_async) return deliver(*this, r, rk, aux);
        if (!ok || !get(r, a_value, x)) return inside();
        if (!truthy(d)) return deliver(*this, x, rk, aux);
        g->delegating = false;
        if (mode == 2) return resume_gen(g, 2, x, rk, aux);
        g->stack.pop_back();  // the delegate is done: the yield* expression is its value
        g->pc = g->delegate_exit;
        return resume_gen(g, 0, x, rk, aux);
      }
      if (mode == 1) {
        // No throw method: the delegate is closed and the protocol violation reported.
        Value ret;
        if (!get(it, intern_ascii("return"), ret)) return inside();
        Value ignored;
        if (is_callable(ret) && !call(ret, it, nullptr, 0, ignored)) return inside();
        g->delegating = false;
        throw_type("The iterator does not provide a 'throw' method");
        Value e = exc;
        has_exc = false;
        return resume_gen(g, 1, e, rk, aux);
      }
    }
    g->delegating = false;
  }
  if (g->state == G_DONE || (g->state == G_START && mode != 0)) {
    g->state = G_DONE;
    g->stack.clear();
    if (mode == 1) return throw_value(v);
    return deliver(*this, g->is_async ? v : iter_result(mode == 2 ? v : Value(), true), rk, aux);
  }
  FuncProto* p = g->fn->code;
  if (fp + 1 >= frames_end || fp - frames >= S.max_depth || sp + g->stack.size() + p->max_stack + 12 > stack_end) return throw_error("RangeError", "Maximum call stack size exceeded");
  Value* bottom = sp;
  for (Value& x : g->stack) *sp++ = x;
  bool started = g->state == G_SUSPENDED;
  Frame* f = ++fp;
  f->fn = g->fn;
  f->code = p;
  f->pc = p->code.data() + g->pc;
  f->base = bottom + 2;
  f->thisv = g->thisv;
  f->new_target = g->new_target;
  f->rk = rk;
  f->construct = false;
  f->entry = f->is_gen = false;
  f->aux = aux;
  f->gen = g;
  f->is_gen = true;
  for (auto& h : g->handlers) handlers.push_back(Handler{f, p->code.data() + h.pc, bottom + h.sp, h.finally});
  g->handlers.clear();
  g->stack.clear();
  g->state = G_RUNNING;
  g->delegating = false;
  if (!started) return true;
  if (mode == 0) {
    *sp++ = v;
    return true;
  }
  if (mode == 1) return throw_value(v);
  g->ret = v;
  return throw_value(Value::uninit());  // the frame's finally blocks run, then it returns g->ret (do_throw)
}

bool StateImpl::resume_nested(GenObj* g, int mode, Value v, Value& out) {
  ensure_stack();
  CEntry entry(*this);
  KeepRealm keep(*this);
  if (run_depth > 180 || c_stack_low()) return throw_error("RangeError", "Maximum call stack size exceeded");
  Value* save = sp;
  Frame* before = fp;
  bool ok = resume_gen(g, mode, v, R_NORMAL, 0);
  if (fp != before) {
    fp->entry = true;
    ok = run();
  }
  if (ok) out = sp[-1];
  sp = save;
  return ok;
}

static NRes async_continue(State& S, const CallArgs& a, void* data) {
  // `this` is the coroutine (the function is bound to it); data: 0 the awaited promise was fulfilled, 1 rejected
  GenObj* co = static_cast<GenObj*>(as_obj(a.this_val));
  if (!S.I->async_step(co, data ? 1 : 0, a[0])) return NRes::err();
  return NRes::ret();
}

// V is awaited: CONTINUATION (bound to CO; its data 0 for fulfilled, 1 for rejected) runs when it settles.
bool StateImpl::await_then(Value v, GenObj* co, NativeFn continuation) {
  Value args[3] = {v, Value(), Value()}, ignored;
  for (int i = 0; i < 2; i++) {
    Function* b = new_function(F_BOUND);
    b->target = new_native("", continuation, 1, reinterpret_cast<void*>(static_cast<std::intptr_t>(i)));
    b->bound_this = ov(co);
    args[1 + i] = ov(b);
  }
  return call(get_data(generics, intern_ascii("awaitValue")), Value(), args, 3, ignored);
}

bool StateImpl::async_step(GenObj* co, int mode, Value v) {
  Value out, ignored;
  if (!resume_nested(co, mode, v, out)) {
    Value e = exc;
    has_exc = false;
    return call(co->reject, Value(), &e, 1, ignored);
  }
  if (co->state == G_DONE) return call(co->resolve, Value(), &out, 1, ignored);
  return await_then(out, co, async_continue);
}

static NRes agen_continue(State& S, const CallArgs& a, void* data) {
  if (!S.I->agen_step(static_cast<GenObj*>(as_obj(a.this_val)), data ? 1 : 0, a[0])) return NRes::err();
  return NRes::ret();
}

// Runs an async generator for the request at the head of its queue, until it awaits (it goes on when the promise
// settles), yields or ends (the request's promise is settled and the next request is taken).
bool StateImpl::agen_step(GenObj* g, int mode, Value v) {
  g->awaiting = false;
  Value out, ignored;
  bool ok = resume_nested(g, mode, v, out);
  while (ok && g->state != G_DONE && g->awaiting) {
    if (await_then(out, g, agen_continue)) return true;
    Value e = exc;  // reading the promise's constructor threw: thrown at the await
    has_exc = false;
    g->awaiting = false;
    ok = resume_nested(g, 1, e, out);
  }
  GenObj::Request r = g->queue.front();
  g->queue.erase(g->queue.begin());
  if (!ok) {
    Value e = exc;
    has_exc = false;
    if (!call(r.reject, Value(), &e, 1, ignored)) return false;
  } else {
    Value res = iter_result(out, g->state == G_DONE);
    if (!call(r.resolve, Value(), &res, 1, ignored)) return false;
  }
  return agen_drain(g);
}

// The operand of a return() that found the generator not running settled.
static NRes agen_returned(State& S, const CallArgs& a, void* data) {
  StateImpl& I = *S.I;
  GenObj* g = static_cast<GenObj*>(as_obj(a.this_val));
  GenObj::Request r = g->queue.front();
  g->queue.erase(g->queue.begin());
  g->awaiting = false;
  Value ignored, res = data ? a[0] : I.iter_result(a[0], true);
  if (!I.call(data ? r.reject : r.resolve, Value(), &res, 1, ignored) || !I.agen_drain(g)) return NRes::err();
  return NRes::ret();
}

// The same for one suspended at a yield.
static NRes agen_return(State& S, const CallArgs& a, void* data) {
  if (!S.I->agen_step(static_cast<GenObj*>(as_obj(a.this_val)), data ? 1 : 2, a[0])) return NRes::err();
  return NRes::ret();
}

bool StateImpl::agen_drain(GenObj* g) {
  while (!g->queue.empty() && g->state != G_RUNNING && !g->awaiting) {
    GenObj::Request r = g->queue.front();
    if (g->state == G_DONE || (g->state == G_START && r.mode != 0)) {
      g->state = G_DONE;
      g->stack.clear();
      if (r.mode == 2) {  // what return() is given is awaited
        g->awaiting = true;
        if (await_then(r.v, g, agen_returned)) return true;
        g->awaiting = false;
        r.v = exc;
        has_exc = false;
        r.mode = 1;
      }
      g->queue.erase(g->queue.begin());
      Value ignored, res = r.mode == 1 ? r.v : iter_result(Value(), true);
      if (!call(r.mode == 1 ? r.reject : r.resolve, Value(), &res, 1, ignored)) return false;
      continue;
    }
    if (r.mode == 2 && g->yielding) {  // the operand of the return a yield becomes is awaited first
      g->yielding = false;
      g->awaiting = true;
      if (await_then(r.v, g, agen_return)) return true;
      Value e = exc;
      has_exc = false;
      return agen_step(g, 1, e);
    }
    return agen_step(g, r.mode, r.v);
  }
  return true;
}

bool StateImpl::settle_waiter(std::size_t i, const char* how) {
  Value resolve = waiters[i].resolve, v = sv(intern_ascii(how)), ignored;
  waiters.erase(waiters.begin() + static_cast<std::ptrdiff_t>(i));
  return call(resolve, Value(), &v, 1, ignored);
}

void StateImpl::run_jobs() {
  if (!waiters.empty()) {
    double now = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
    for (std::size_t i = 0; i < waiters.size();) {
      if (waiters[i].deadline > now) i++;
      else settle_waiter(i, "timed-out");  // a promise's resolving function given a string: it cannot fail
    }
  }
  while (job_head < jobs.size()) {
    Value fn = jobs[job_head++], ignored;
    if (!call(fn, Value(), nullptr, 0, ignored)) {
      Result r = error_result();
      if (S.job_error) S.job_error(r);
      else S.err("Uncaught (in a promise job) " + r.exc_type + (r.exc_type.empty() ? "" : ": ") + r.message + "\n");
    }
  }
  jobs.clear();
  job_head = 0;
}

NRes gen_resume(State& S, const CallArgs& a, void*) { return S.error("TypeError", "A generator method was called in a way nfcast-js does not support"); }

bool StateImpl::instance_of(Value v, Value ctor, bool& out, bool ordinary) {
  if (!ordinary && ctor.t == T_OBJ) {
    Value h;
    if (!get(ctor, sym_hasInstance, h)) return false;
    Prop* dflt = find_own(function_proto, sym_hasInstance);
    if (!h.is_nullish() && !(dflt && h.t == T_OBJ && dflt->v.p == h.p)) {
      if (!is_callable(h)) return throw_type("Symbol.hasInstance is not a function");
      Value r;
      if (!call(h, ctor, &v, 1, r)) return false;
      out = truthy(r);
      return true;
    }
  }
  if (!is_callable(ctor)) return throw_type("Right-hand side of 'instanceof' is not %s", ctor.t == T_OBJ ? "callable" : "an object");
  Function* f = static_cast<Function*>(as_obj(ctor));
  while (f->fkind == F_BOUND) f = f->target;
  out = false;
  if (v.t != T_OBJ) return true;
  Value pv;
  if (!get(ov(f), a_prototype, pv)) return false;
  if (pv.t != T_OBJ) return throw_type("Function has non-object prototype in instanceof check");
  Object* o = nullptr;
  if (!get_proto(as_obj(v), o)) return false;
  while (o) {
    if (o == as_obj(pv)) {
      out = true;
      break;
    }
    if (!get_proto(o, o)) return false;
  }
  return true;
}

namespace {

// A function or class that has no name yet, as the value of the computed key K: named after it.
void name_value(StateImpl& I, Value v, const Key& k) {
  if (v.t != T_OBJ || as_obj(v)->cls != C_FUNCTION) return;
  Function* fn = static_cast<Function*>(as_obj(v));
  if (!fn->materialized) {
    fn->name = I.key_name(k, nullptr);
    return;
  }
  Prop* p = I.find_own(fn, I.a_name);  // a class with static members may have a `name` of its own
  if (p && p->flags == P_CONFIG && p->v.t == T_STR && as_str(p->v)->s.empty()) p->v = sv(I.key_name(k, nullptr));
}

// The slow paths of the operators: operands at sp[-2] and sp[-1], the result replaces them.
bool add_slow(StateImpl& I) {
  Value a = I.sp[-2], b = I.sp[-1];
  // short text and a number: built in place
  if ((a.t == T_STR && b.t == T_NUM && as_str(a)->s.size() < 100) || (a.t == T_NUM && b.t == T_STR && as_str(b)->s.size() < 100)) {
    char16_t buf[24];
    const std::u16string_view text = as_str(a.t == T_STR ? a : b)->s, digits = int_digits(a.t == T_STR ? b.n : a.n, buf);
    if (!digits.empty()) {
      I.sp[-2] = sv(a.t == T_STR ? I.new_str(text, digits) : I.new_str(digits, text));
      I.sp--;
      return true;
    }
  }
  if (!I.to_primitive(I.sp[-2], 0, a) || !I.to_primitive(I.sp[-1], 0, b)) return false;
  if (a.t == T_STR || b.t == T_STR) {
    Str *x, *y;
    if (!I.to_str(a, x) || !I.to_str(b, y)) return false;
    if (x->s.size() + y->s.size() > kMaxStr) return I.throw_error("RangeError", "Invalid string length");
    // long results stay in two halves (ROPE)
    I.sp[-2] = y->s.empty() ? sv(x) : x->s.empty() ? sv(y) : x->s.size() + y->s.size() >= 128 ? sv(I.new_rope(x, y)) : sv(I.new_str(x->s, y->s));
  } else {
    Value x, y;
    if (!I.to_numeric(a, x) || !I.to_numeric(b, y)) return false;
    if (x.t == T_BIGINT || y.t == T_BIGINT) {
      if (x.t != y.t) return I.throw_type("Cannot mix BigInt and other types, use explicit conversions");
      if (!I.bigint_binary(OP_ADD, x, y, x)) return false;
      I.sp[-2] = x;
    } else {
      I.sp[-2] = Value::number(x.n + y.n);
    }
  }
  I.sp--;
  return true;
}

// The operands as numerics; true when both are BigInts (a mix is a TypeError).
bool numerics(StateImpl& I, Value& x, Value& y, bool& big) {
  if (!I.to_numeric(I.sp[-2], x) || !I.to_numeric(I.sp[-1], y)) return false;
  big = x.t == T_BIGINT;
  if ((x.t == T_BIGINT) != (y.t == T_BIGINT)) return I.throw_type("Cannot mix BigInt and other types, use explicit conversions");
  return true;
}

double js_pow(double a, double b) {
  if (b != b) return NAN;
  if (b == 0) return 1;
  if ((a == 1 || a == -1) && std::isinf(b)) return NAN;
  return std::pow(a, b);
}

bool arith(StateImpl& I, int op) {
  Value xv, yv;
  bool big;
  if (!numerics(I, xv, yv, big)) return false;
  if (big) {
    if (!I.bigint_binary(op, xv, yv, xv)) return false;
    I.sp[-2] = xv;
    I.sp--;
    return true;
  }
  double x = xv.n, y = yv.n;
  double r;
  switch (op) {
    case OP_SUB: r = x - y; break;
    case OP_MUL: r = x * y; break;
    case OP_DIV: r = x / y; break;
    case OP_MOD: r = std::fmod(x, y); break;
    default: r = js_pow(x, y);
  }
  I.sp[-2] = Value::number(r);
  I.sp--;
  return true;
}

bool bitop(StateImpl& I, int op) {
  Value xv, yv;
  bool big;
  if (!numerics(I, xv, yv, big)) return false;
  if (big) {
    if (!I.bigint_binary(op, xv, yv, xv)) return false;
    I.sp[-2] = xv;
    I.sp--;
    return true;
  }
  std::int32_t x, y;
  if (!I.to_int32(xv, x) || !I.to_int32(yv, y)) return false;
  double r;
  switch (op) {
    case OP_BAND: r = x & y; break;
    case OP_BOR: r = x | y; break;
    case OP_BXOR: r = x ^ y; break;
    case OP_SHL: r = static_cast<std::int32_t>(static_cast<std::uint32_t>(x) << (y & 31)); break;
    case OP_SHR: r = x >> (y & 31); break;
    default: r = static_cast<std::uint32_t>(x) >> (y & 31);
  }
  I.sp[-2] = Value::number(r);
  I.sp--;
  return true;
}

bool compare(StateImpl& I, int op) {
  Value a, b;
  if (!I.to_primitive(I.sp[-2], 1, a) || !I.to_primitive(I.sp[-1], 1, b)) return false;
  bool r;
  if (a.t == T_STR && b.t == T_STR) {
    int c = as_str(a)->s.compare(as_str(b)->s);
    r = op == OP_LT ? c < 0 : op == OP_LE ? c <= 0 : op == OP_GT ? c > 0 : c >= 0;
  } else if (a.t == T_BIGINT || b.t == T_BIGINT) {
    // A string against a BigInt is read as a BigInt; one that is not, or a NaN, compares as undefined (false).
    Value x = a, y = b;
    int c = 2;
    bool ok = true;
    if (a.t == T_STR) ok = I.bigint_from_text(as_str(a)->s, x);
    else if (b.t == T_STR) ok = I.bigint_from_text(as_str(b)->s, y);
    if (ok) {
      if (!I.to_numeric(x, x) || !I.to_numeric(y, y)) return false;
      if (x.t == T_BIGINT) c = I.bigint_compare(x, y);
      else if ((c = I.bigint_compare(y, x)) != 2) c = -c;
    }
    r = c != 2 && (op == OP_LT ? c < 0 : op == OP_LE ? c <= 0 : op == OP_GT ? c > 0 : c >= 0);
  } else {
    double x, y;
    if (!I.to_number(a, x) || !I.to_number(b, y)) return false;
    r = op == OP_LT ? x < y : op == OP_LE ? x <= y : op == OP_GT ? x > y : x >= y;
  }
  I.sp[-2] = Value::boolean(r);
  I.sp--;
  return true;
}

Str* type_atom(StateImpl& I, Value v) {
  switch (v.t) {
    case T_UNDEF: return I.a_undefined;
    case T_BOOL: return I.a_boolean;
    case T_NUM: return I.a_number;
    case T_STR: return I.a_string;
    case T_SYM: return I.a_symbol;
    case T_BIGINT: return I.intern_ascii("bigint");
    case T_OBJ: return as_obj(v)->cls == C_FUNCTION ? I.a_function : I.a_object;
    default: return I.a_object;
  }
}

// Whether a class element or field K may be defined on O: throws when O already has it fixed, or takes no more.
bool can_define(StateImpl& I, Object* o, const Key& k) {
  if (o->is_proxy) return true;
  Value cur;
  std::uint8_t fl = 0;
  int have = I.get_own(o, k, cur, &fl);
  if (have < 0) return false;
  if (have ? !(fl & P_CONFIG) : !o->extensible) return I.throw_type("Cannot define property %s, object is not extensible or the property is not configurable", I.inspect(I.key_value(k), 0).c_str());
  return true;
}

bool tdz(StateImpl& I, FuncProto* code, int name) {
  if (name && as_str(code->consts[name - 1])->s == u"this")
    return I.throw_error("ReferenceError", "Must call super constructor in derived class before accessing 'this' or returning from derived constructor");
  return I.throw_error("ReferenceError", "Cannot access '%s' before initialization", name ? utf16_to_utf8(as_str(code->consts[name - 1])->s).c_str() : "this binding");
}

// Replaces the array at the top of the stack by its elements; the count, or -1 when the stack is full.
int spread_args(StateImpl& I) {
  Array* a = static_cast<Array*>(as_obj(I.sp[-1]));
  std::size_t n = a->elems.size();
  if (I.sp + n + 10 > I.stack_end) {
    stack_overflow(I);
    return -1;
  }
  I.sp--;
  for (std::size_t i = 0; i < n; i++) I.sp[i] = a->elems[i].is_uninit() ? Value() : a->elems[i];
  I.sp += n;
  return static_cast<int>(n);
}

}  // namespace

#define CHECK(x) \
  do {           \
    if (!(x)) goto do_throw; \
  } while (0)

Function* StateImpl::make_closure(Frame* f, int proto) {
  FuncProto* p = f->code->protos[proto];
  Function* fn = new_closure(p);
  fn->upvals.reserve(p->upvals.size());
  for (const UpvalDesc& u : p->upvals) fn->upvals.push_back(u.from_local ? static_cast<Cell*>(f->base[u.index].p) : f->fn->upvals[u.index]);
  if (p->fkind == F_ARROW) {
    fn->bound_this = f->thisv;
    fn->home = f->fn->home;
    if (!f->new_target.is_undefined()) fn->bound_args.push_back(f->new_target);
  }
  return fn;
}

Str* StateImpl::type_name(Value v) { return type_atom(*this, v); }

bool StateImpl::aot_binary(int op, Value a, Value b) {
  sp[0] = a;
  sp[1] = b;
  sp += 2;
  if (!(op == OP_ADD ? add_slow(*this) : compare(*this, op))) return false;
  aot_ret = *--sp;
  return true;
}

bool StateImpl::global_decl(Str* name, int what) {
  Prop* p = find_own(global, name);
  auto taken = [&] { return throw_error("SyntaxError", "Identifier '%s' has already been declared", utf16_to_utf8(name->s).c_str()); };
  switch (what) {
    case GD_CHECK_LEX: return find_own(lexicals, name) || (p && !(p->flags & P_CONFIG)) ? taken() : true;
    case GD_CHECK_VAR:
    case GD_CHECK_FUNC:
      if (find_own(lexicals, name)) return taken();
      if (p ? what == GD_CHECK_FUNC && !(p->flags & P_CONFIG) && ((p->flags & P_ACCESSOR) || (p->flags & (P_WRITABLE | P_ENUM)) != (P_WRITABLE | P_ENUM)) : !global->extensible)
        return throw_type("Cannot declare global %s '%s'", what == GD_CHECK_FUNC ? "function" : "variable", utf16_to_utf8(name->s).c_str());
      return true;
    case GD_LET:
    case GD_CONST:
      if (p) {  // it hides a property of the global object: one GLOBAL_CACHE may know, so the property moves. To the front:
                // properties only ever move down, so no instruction remembers it there (the end may be where it was)
        Prop moved = *p;
        remove_prop(global, name);
        global->props.push_front(moved);
      }
      add_prop(lexicals, name, Value::uninit(), what == GD_LET ? P_DATA : P_ENUM);
      return true;
    case GD_ANNEX_B:
    case GD_EVAL_ANNEX_B:  // a block's function that also is a variable: not when that cannot be
      if (find_own(lexicals, name)) return true;
      if (!p && global->extensible) add_prop(global, name, Value(), what == GD_ANNEX_B ? P_WRITABLE | P_ENUM : P_DATA);
      return true;
    default:
      if (!p && global->extensible) add_prop(global, name, Value(), what == GD_VAR ? P_WRITABLE | P_ENUM : P_DATA);
      return true;
  }
}

// THREADED: where there is computed goto, the hot instructions jump to the next one's code themselves (NEXT),
// which spares the loop's shared jump. A case that has locals with destructors ends with a plain break.
// LOCAL_SP: a hot instruction (HOT ... HNEXT) keeps the stack pointer and the pc in the loop's own variables (lsp, pc);
// the members that everything else reads, sp and f->pc, are written only before it calls out (HS, HCHECK) and on entry to
// any other instruction (CASE). An instruction that is not hot uses sp, and lsp is taken from it when the next one starts.
// WebAssembly has none: each jump would go through one more shared one. The switch is as fast in V8's optimised code and
// faster in its baseline code, which run() stays in until it is entered again.
#if defined(__GNUC__) && !defined(__wasm__)
#define NFCAST_JS_THREADED 1
// Only pc is carried from one instruction to the next: ip is made of it again at each label, so that both need not be kept in
// registers. A `case` is reached with ip set (OP_AOT's is not pc - 1), so HOT_AS skips the label of the case that it shares.
#define HOT(op)                        \
  L_##op : ip = pc - 1;                \
  [[fallthrough]];                     \
  case op:                             \
  in_##op : __attribute__((unused));
#define HOT_AS(op, other) HOT(op) goto in_##other;
#define HNEXT goto* kNext[(pc++)->op]
#define NEXT  \
  do {        \
    lsp = sp; \
    HNEXT;    \
  } while (0)
#else
#define HOT(op) case op:
#define HOT_AS(op, other) case op:
#define HNEXT goto next_hot
#define NEXT break
#endif
#define CASE(op) HOT(op) sp = lsp; f->pc = pc;
#define HS (sp = lsp, f->pc = pc, this)
#define HCHECK(x)               \
  do {                          \
    sp = lsp;                   \
    f->pc = pc;                 \
    if (!(x)) goto do_throw;    \
    lsp = sp;                   \
  } while (0)
#define HGC_POLL()                                    \
  do {                                                \
    if (gc_pending && run_depth == 1) HS->collect(); \
  } while (0)

static inline bool truth(StateImpl& I, const Value& v) { return v.t == T_BOOL ? v.b : v.t == T_OBJ || (v.t == T_NUM ? v.n == v.n && v.n != 0 : I.truthy(v)); }

// The remainder: the machine's for two integers that fit (and not for -0, whose remainder is -0).
static inline double js_mod(double x, double y) {
  if (x > 0 && x < y) return x;
  if (x > 0 && y >= 1 && x < 2147483648.0 && y < 2147483648.0) {
    std::uint32_t i = static_cast<std::uint32_t>(static_cast<std::int32_t>(x)), j = static_cast<std::uint32_t>(static_cast<std::int32_t>(y));
    if (static_cast<double>(static_cast<std::int32_t>(i)) == x && static_cast<double>(static_cast<std::int32_t>(j)) == y) return static_cast<double>(static_cast<std::int32_t>(i % j));
  }
  return std::fmod(x, y);
}

// FAST_GET: the property where SITE's instruction found it the last time (see get_named), or null.
static inline Prop* cached_prop(Object* o, const Str* name, const Ins* site) {
  std::size_t at = static_cast<std::uint32_t>(site->b) - 1u;
  return at < o->props.size() && o->props[at].key == name && !o->is_proxy ? &o->props[at] : nullptr;
}
// x.length of an array, of a loop's condition mostly (get_named answers it too).
static inline bool is_array_length(const StateImpl& I, const Object* o, const GcObj* name) {
  return name == I.a_length && o->cls == C_ARRAY && !o->is_proxy;
}
// A value in two parts. A tag and a number are written separately, and a 16-byte load of both would wait for the two
// stores to reach the cache, so the hot instructions copy with this and not with `=`.
static inline void copy_to(Value& to, const Value& from) {
  std::uint64_t bits;
  to.t = from.t;
  std::memcpy(&bits, &from.n, sizeof bits);
  std::memcpy(&to.n, &bits, sizeof bits);
}
// X[I] and X[I] = V where a look at the operands settles it: an element that is there, of an array or a typed array.
static inline bool elem_at(Value& to, Object* o, std::uint32_t i) {
  if (o->cls == C_ARRAY) {
    const Array* a = static_cast<const Array*>(o);
    if (i >= a->elems.size() || a->elems[i].is_uninit()) return false;
    copy_to(to, a->elems[i]);
    return true;
  }
  double d;
  if (o->cls != C_TYPEDARRAY || !aot_ta_num(static_cast<TypedArrayObj*>(o), i, d)) return false;
  to = Value::number(d);
  return true;
}
static inline bool elem_put(StateImpl& I, Object* o, std::uint32_t i, const Value& v) {
  if (o->cls == C_ARRAY) {
    Array* a = static_cast<Array*>(o);
    if (i >= a->elems.size() || a->elems[i].is_uninit() || a->frozen) return false;
    copy_to(a->elems[i], v);
    return true;
  }
  return o->cls == C_TYPEDARRAY && v.t == T_NUM && aot_ta_store(I, static_cast<TypedArrayObj*>(o), i, v.n);
}
static inline bool elem_to(Value& to, const Value& x, const Value& y) {
  std::uint32_t i;
  return x.t == T_OBJ && y.t == T_NUM && is_index_num(y.n, i) && elem_at(to, as_obj(x), i);
}
static inline bool elem_from(StateImpl& I, const Value& x, const Value& y, const Value& v) {
  std::uint32_t i;
  return x.t == T_OBJ && y.t == T_NUM && is_index_num(y.n, i) && elem_put(I, as_obj(x), i, v);
}
// A hole, or the element just past the end, of an ordinary array (PLAIN_PROTOS: no setter can be in the way).
static inline bool elem_add(StateImpl& I, Object* o, std::uint32_t i, const Value& v) {
  if (o->cls != C_ARRAY) return false;
  Array* a = static_cast<Array*>(o);
  if (i > a->elems.size() || a->frozen || a->fixed_len || a->sparse || !a->extensible || a->is_proxy || a->proto != I.array_proto || !I.plain_protos()) return false;
  if (i == a->elems.size()) a->elems.push_back(v);
  else a->elems[i] = v;
  return true;
}

bool State::get_index(Value obj, std::uint32_t i, Value* out) {
  return (obj.t == T_OBJ && elem_at(*out, as_obj(obj), i)) || I->get_prop(obj, I->key_index(i), *out) >= 0;
}
bool State::set_index(Value obj, std::uint32_t i, Value v) {
  return (obj.t == T_OBJ && (elem_put(*I, as_obj(obj), i, v) || elem_add(*I, as_obj(obj), i, v))) || I->put_prop(obj, I->key_index(i), v) >= 0;
}

bool StateImpl::run() {
#ifdef NFCAST_JS_THREADED
  static void* const kNext[] = {
#define X(n) &&L_OP_##n,
      NFCAST_JS_OPS(X)
#undef X
  };
#endif
  Frame* const entry = fp;
  run_depth++;
  if (S.gc_stress) gc_pending = true;  // stays set: see collect
  deepest = frames_end - 1 - frames > S.max_depth ? frames + S.max_depth : frames_end - 1;
  Frame* f;
  const Ins* pc;
  Value* lsp;
  Value* base;
  FuncProto* code;
  Value rv;
  Ins left;  // OP_AOT: the instruction its entry was written over
  const Ins* ip = nullptr;  // the instruction being run: read in place (`in`), not copied
#define in (*ip)
  bool raise = has_exc;  // entered with an exception to raise in the top frame (a generator's throw() or return())
// A collection may run where a frame was entered or left and at a jump: every loop and every call passes one.
#define GC_POLL() \
  do {            \
    if (gc_pending && run_depth == 1) collect(); \
  } while (0)
reload:
  f = fp;
  if (!realms.empty() && f->fn->realm != realm) enter_realm(f->fn->realm);
  pc = f->pc;
  base = f->base;
  code = f->code;
  GC_POLL();
  if (raise) {
    raise = false;
    goto do_throw;
  }
  for (;;) {
    lsp = sp;
#ifndef NFCAST_JS_THREADED
  next_hot:
#endif
    ip = pc++;
  dispatch:
    switch (in.op) {
      HOT(OP_PUSH_CONST) copy_to(*lsp++, code->consts[in.a]); HNEXT;
      HOT(OP_PUSH_INT) *lsp++ = Value::number(in.a); HNEXT;
      HOT(OP_PUSH_UNDEF) *lsp++ = Value(); HNEXT;
      HOT(OP_PUSH_NULL) *lsp++ = Value::null(); HNEXT;
      HOT(OP_PUSH_TRUE) *lsp++ = Value::boolean(true); HNEXT;
      HOT(OP_PUSH_FALSE) *lsp++ = Value::boolean(false); HNEXT;
      HOT(OP_PUSH_THIS)
        if (f->thisv.is_uninit()) {
          HS->throw_error("ReferenceError", "Must call super constructor in derived class before accessing 'this' or returning from derived constructor");
          goto do_throw;
        }
        copy_to(*lsp++, f->thisv);
        HNEXT;
      HOT(OP_POP) lsp--; HNEXT;
      HOT(OP_DUP)
        copy_to(lsp[0], lsp[-1]);
        lsp++;
        HNEXT;
      HOT(OP_PICK) {
        copy_to(*lsp, lsp[-1 - in.a]);
        lsp++;
        HNEXT;
      }
      HOT(OP_DUP2)
        copy_to(lsp[0], lsp[-2]);
        copy_to(lsp[1], lsp[-1]);
        lsp += 2;
        HNEXT;
      HOT(OP_SWAP) std::swap(lsp[-1], lsp[-2]); HNEXT;
      HOT(OP_ROT3) {
        Value t = lsp[-1];
        lsp[-1] = lsp[-2];
        lsp[-2] = lsp[-3];
        lsp[-3] = t;
        HNEXT;
      }
      CASE(OP_ROT4) {
        Value t = sp[-1];
        sp[-1] = sp[-2];
        sp[-2] = sp[-3];
        sp[-3] = sp[-4];
        sp[-4] = t;
        break;
      }
      CASE(OP_NOP) break;

      // ---- variables ----
      HOT(OP_GET_LOCAL)
        if (base[in.a].is_uninit()) {
          tdz(*HS, code, in.b);
          goto do_throw;
        }
        copy_to(*lsp++, base[in.a]);
        HNEXT;
      HOT(OP_SET_LOCAL)
        if (base[in.a].is_uninit()) {
          tdz(*HS, code, in.b);
          goto do_throw;
        }
        copy_to(base[in.a], lsp[-1]);
        HNEXT;
      HOT(OP_INIT_LOCAL) copy_to(base[in.a], *--lsp); HNEXT;

      // ---- fused pairs: `pc++` skips the second instruction, whose work is done ----
      HOT(OP_PUT_LOCAL)  // SET_LOCAL; POP
        if (base[in.a].is_uninit()) {
          tdz(*HS, code, in.b);
          goto do_throw;
        }
        copy_to(base[in.a], *--lsp);
        pc++;
        HNEXT;
      HOT(OP_GET_LOCAL2) {  // GET_LOCAL (the low half of a); GET_LOCAL (the high half)
        const Value& x = base[in.a & 0xffff];
        const Value& y = base[in.a >> 16];
        if (x.is_uninit()) {
          tdz(*HS, code, in.b);
          goto do_throw;
        }
        copy_to(*lsp++, x);
        if (!y.is_uninit()) {  // an uninitialized one is the second instruction's to report
          copy_to(*lsp++, y);
          pc++;
        }
        HNEXT;
      }
      HOT_AS(OP_LOCAL_PROP, OP_LOCAL_METHOD)    // GET_LOCAL; GET_PROP
      HOT_AS(OP_LOCAL_METHOD, OP_THIS_METHOD)  // GET_LOCAL; GET_METHOD
      HOT_AS(OP_THIS_METHOD, OP_THIS_PROP)   // PUSH_THIS; GET_METHOD
      HOT(OP_THIS_PROP) {   // PUSH_THIS; GET_PROP
        // An object whose property a look settles (get_named, with the second instruction's cache). Anything else, an
        // uninitialized binding too, is not an object: then this is the first instruction alone.
        const bool of_this = in.op == OP_THIS_PROP || in.op == OP_THIS_METHOD, method = in.op == OP_LOCAL_METHOD || in.op == OP_THIS_METHOD;
        const Value& b = of_this ? f->thisv : base[in.a];
        if (b.t == T_OBJ) {
          const Prop* p = cached_prop(as_obj(b), as_str(code->consts[pc->a]), pc);
          if (p && !(p->flags & P_ACCESSOR)) {
            copy_to(*lsp++, p->v);
            if (method) copy_to(*lsp++, b);
            pc++;
            HNEXT;
          }
          if (in.op == OP_LOCAL_PROP && is_array_length(*this, as_obj(b), code->consts[pc->a].p)) {
            const double n = static_cast<double>(static_cast<const Array*>(as_obj(b))->elems.size());
            lsp->t = T_NUM;
            (lsp++)->n = n;
            pc++;
            HNEXT;
          }
        }
        Value out;
        if (b.t == T_OBJ && get_named(as_obj(b), as_str(code->consts[pc->a]), const_cast<Ins*>(pc), out)) {
          *lsp++ = out;
          if (method) *lsp++ = b;
          pc++;
          HNEXT;
        }
        if (b.is_uninit()) {
          if (of_this) HS->throw_error("ReferenceError", "Must call super constructor in derived class before accessing 'this' or returning from derived constructor");
          else tdz(*HS, code, in.b);
          goto do_throw;
        }
        *lsp++ = b;
        HNEXT;
      }
#define NFCAST_JS_INT_OP(OP, EXPR)                                                \
  HOT(OP) /* PUSH_INT; the operator */                                          \
    if (lsp[-1].t == T_NUM) {                                                      \
      double x = lsp[-1].n;                                                        \
      (void)x;                                                                    \
      lsp[-1] = EXPR;                                                              \
      pc++;                                                                       \
    } else {                                                                      \
      *lsp++ = Value::number(in.a);                                                \
    }                                                                             \
    HNEXT;
      NFCAST_JS_INT_OP(OP_ADD_INT, Value::number(x + in.a))
      NFCAST_JS_INT_OP(OP_SUB_INT, Value::number(x - in.a))
      NFCAST_JS_INT_OP(OP_MUL_INT, Value::number(x * in.a))
      NFCAST_JS_INT_OP(OP_MOD_INT, Value::number(js_mod(x, in.a)))
      NFCAST_JS_INT_OP(OP_BAND_INT, Value::number(num_to_int32(x) & in.a))
      NFCAST_JS_INT_OP(OP_BOR_INT, Value::number(num_to_int32(x) | in.a))
      NFCAST_JS_INT_OP(OP_BXOR_INT, Value::number(num_to_int32(x) ^ in.a))
      NFCAST_JS_INT_OP(OP_SHL_INT, Value::number(static_cast<std::int32_t>(static_cast<std::uint32_t>(num_to_int32(x)) << (in.a & 31))))
      NFCAST_JS_INT_OP(OP_SHR_INT, Value::number(num_to_int32(x) >> (in.a & 31)))
      NFCAST_JS_INT_OP(OP_USHR_INT, Value::number(static_cast<std::uint32_t>(num_to_int32(x)) >> (in.a & 31)))
      NFCAST_JS_INT_OP(OP_LT_INT, Value::boolean(x < in.a))
      HOT(OP_SEQ_INT) { /* PUSH_INT; SEQ, and a JMP_F after them */
        if (lsp[-1].t == T_NUM) {
          const bool r = lsp[-1].n == in.a;
          if (pc[1].op == OP_JMP_F) {
            lsp--;
            pc = r ? pc + 2 : code->code.data() + pc[1].a;
            HGC_POLL();
            HNEXT;
          }
          lsp[-1] = Value::boolean(r);
          pc++;
          HNEXT;
        }
        *lsp++ = Value::number(in.a);
        HNEXT;
      }
#undef NFCAST_JS_INT_OP
      HOT(OP_ADD_PUT)  // ADD; SET_LOCAL; POP
        if (lsp[-2].t == T_NUM && lsp[-1].t == T_NUM && !base[pc->a].is_uninit()) {
          lsp -= 2;
          base[pc->a] = Value::number(lsp[0].n + lsp[1].n);
          pc += 2;
        } else {
          HCHECK(add_slow(*this));
        }
        HNEXT;
      HOT(OP_LOCALS_JF_LT) {  // GET_LOCAL; GET_LOCAL; JF_LT
        const Value &x = base[in.a], &y = base[pc->a];
        if (x.t == T_NUM && y.t == T_NUM) {
          pc = x.n < y.n ? pc + 2 : code->code.data() + pc[1].a;
          HGC_POLL();
          HNEXT;
        }
        if (x.is_uninit()) {
          tdz(*HS, code, in.b);
          goto do_throw;
        }
        copy_to(*lsp++, x);
        HNEXT;
      }
      HOT(OP_LOCALS_ELEM) {  // GET_LOCAL; GET_LOCAL; GET_ELEM
        const Value &x = base[in.a], &y = base[pc->a];
        if (elem_to(*lsp, x, y)) {
          lsp++;
          pc += 2;
          HNEXT;
        }
        if (x.is_uninit()) {
          tdz(*HS, code, in.b);
          goto do_throw;
        }
        copy_to(*lsp++, x);
        HNEXT;
      }
      HOT(OP_LOCAL_INT_ELEM) {  // GET_LOCAL; PUSH_INT; GET_ELEM
        const Value& x = base[in.a];
        if (x.t == T_OBJ && elem_at(*lsp, as_obj(x), static_cast<std::uint32_t>(pc->a))) {
          lsp++;
          pc += 2;
          HNEXT;
        }
        if (x.is_uninit()) {
          tdz(*HS, code, in.b);
          goto do_throw;
        }
        copy_to(*lsp++, x);
        HNEXT;
      }
      HOT(OP_POST_INC) {  // GET_LOCAL; TONUM; DUP; INC or DEC; SET_LOCAL; POP
        Value& x = base[in.a];
        if (x.t == T_NUM) {
          const double n = x.n;
          lsp->t = T_NUM;
          (lsp++)->n = n;
          x.n = pc[2].op == OP_INC ? n + 1 : n - 1;
          pc += 5;
          HNEXT;
        }
        if (x.is_uninit()) {
          tdz(*HS, code, in.b);
          goto do_throw;
        }
        copy_to(*lsp++, x);
        HNEXT;
      }
      HOT(OP_LOCALS_IN_JF) {  // GET_LOCAL; GET_LOCAL; IN; JMP_F
        const Value &x = base[in.a], &y = base[pc->a];
        if (x.t == T_NUM && y.t == T_OBJ && as_obj(y)->cls == C_ARRAY && !as_obj(y)->is_proxy) {
          const Array* a = static_cast<const Array*>(as_obj(y));
          std::uint32_t i;
          if (is_index_num(x.n, i) && i < a->elems.size() && !a->elems[i].is_uninit()) {
            pc += 3;
            HNEXT;
          }
        }
        if (x.is_uninit()) {
          tdz(*HS, code, in.b);
          goto do_throw;
        }
        copy_to(*lsp++, x);
        HNEXT;
      }
      HOT(OP_LOCAL_INT_JF_LT) {  // GET_LOCAL; PUSH_INT; JF_LT
        const Value& x = base[in.a];
        if (x.t == T_NUM) {
          pc = x.n < pc->a ? pc + 2 : code->code.data() + pc[1].a;
          HGC_POLL();
          HNEXT;
        }
        if (x.is_uninit()) {
          tdz(*HS, code, in.b);
          goto do_throw;
        }
        copy_to(*lsp++, x);
        HNEXT;
      }
      HOT(OP_GET_CELL) {
        const Value& v = static_cast<Cell*>(base[in.a].p)->v;
        if (v.is_uninit()) {
          tdz(*HS, code, in.b);
          goto do_throw;
        }
        copy_to(*lsp++, v);
        HNEXT;
      }
      HOT(OP_SET_CELL) {
        Cell* c = static_cast<Cell*>(base[in.a].p);
        if (c->v.is_uninit()) {
          tdz(*HS, code, in.b);
          goto do_throw;
        }
        copy_to(c->v, lsp[-1]);
        if (pc->op == OP_POP) pc++, lsp--;
        HNEXT;
      }
      HOT(OP_INIT_CELL) static_cast<Cell*>(base[in.a].p)->v = *--lsp; HNEXT;
      CASE(OP_INIT_SLOT) base[in.a] = Value::uninit(); break;
      CASE(OP_NEW_CELL) {
        Cell* c = new Cell;
        link(c, G_CELL);
        c->v = Value::uninit();
        base[in.a] = mk(T_CELL, c);
        break;
      }
      CASE(OP_FRESH_CELL) {
        Cell* c = new Cell;
        link(c, G_CELL);
        c->v = static_cast<Cell*>(base[in.a].p)->v;
        base[in.a] = mk(T_CELL, c);
        break;
      }
      HOT(OP_GET_UPVAL) {
        const Value& v = f->fn->upvals[in.a]->v;
        if (v.is_uninit()) {
          tdz(*HS, code, in.b);
          goto do_throw;
        }
        copy_to(*lsp++, v);
        HNEXT;
      }
      HOT(OP_SET_UPVAL) {
        Cell* c = f->fn->upvals[in.a];
        if (in.b >= 0 && c->v.is_uninit()) {  // b -1: the binding's initialization (a module's variable)
          tdz(*HS, code, in.b);
          goto do_throw;
        }
        copy_to(c->v, lsp[-1]);
        if (pc->op == OP_POP) pc++, lsp--;
        HNEXT;
      }
      HOT(OP_GET_GLOBAL) {
        Str* name = as_str(code->consts[in.a]);
        // GLOBAL_CACHE: b remembers where the global's property was, checked by its key (properties move on a delete), or,
        // below zero, where the name is among the script lexicals (which stay where they are)
        if (in.b < 0) {
          Value v = lexicals->props[-in.b - 1].v;
          if (v.is_uninit()) {
            HS->throw_error("ReferenceError", "Cannot access '%s' before initialization", utf16_to_utf8(name->s).c_str());
            goto do_throw;
          }
          *lsp++ = v;
          HNEXT;
        }
        std::size_t at = static_cast<std::size_t>(in.b) - 1;
        if (at < global->props.size() && global->props[at].key == name && !(global->props[at].flags & P_ACCESSOR)) {
          copy_to(*lsp++, global->props[at].v);
          HNEXT;
        }
        if (Prop* lx = find_own(lexicals, name)) {
          const_cast<Ins*>(--pc)->b = -static_cast<int>(lx - lexicals->props.data()) - 1;  // and again, that way
          HNEXT;
        }
        Prop* p = find_own(global, name);
        if (p && !(p->flags & P_ACCESSOR)) {
          const_cast<Ins*>(pc - 1)->b = static_cast<int>(p - global->props.data()) + 1;
          *lsp++ = p->v;
          HNEXT;
        }
        Value v;
        int r = HS->get_prop(ov(global), key_atom(name), v);
        if (r == 0) HS->throw_error("ReferenceError", "%s is not defined", utf16_to_utf8(name->s).c_str());
        HCHECK(r > 0);
        *lsp++ = v;
        HNEXT;
      }
      CASE(OP_SET_GLOBAL) {
        Str* name = as_str(code->consts[in.a]);
        std::size_t at = static_cast<std::size_t>(in.b) - 1;  // GLOBAL_CACHE
        bool cached = in.b > 0 && at < global->props.size() && global->props[at].key == name;
        if (Prop* lx = cached ? nullptr : in.b < 0 ? &lexicals->props[-in.b - 1] : find_own(lexicals, name)) {
          const_cast<Ins*>(pc - 1)->b = -static_cast<int>(lx - lexicals->props.data()) - 1;
          if (lx->v.is_uninit() || !(lx->flags & P_WRITABLE)) {
            if (lx->v.is_uninit()) throw_error("ReferenceError", "Cannot access '%s' before initialization", utf16_to_utf8(name->s).c_str());
            else throw_type("Assignment to constant variable.");
            goto do_throw;
          }
          lx->v = sp[-1];
          NEXT;
        }
        Prop* p = at < global->props.size() && global->props[at].key == name ? &global->props[at] : find_own(global, name);
        if (p) const_cast<Ins*>(pc - 1)->b = static_cast<int>(p - global->props.data()) + 1;
        if (p && !(p->flags & P_ACCESSOR)) {
          if (p->flags & P_WRITABLE) p->v = sp[-1];
          else if (code->strict) {
            throw_type("Cannot assign to read only property '%s' of object", utf16_to_utf8(name->s).c_str());
            goto do_throw;
          }
        } else {
          if (code->strict && !has_prop(global, key_atom(name))) {
            throw_error("ReferenceError", "%s is not defined", utf16_to_utf8(name->s).c_str());
            goto do_throw;
          }
          CHECK(put_prop(ov(global), key_atom(name), sp[-1]) >= 0);
        }
        NEXT;
      }
      CASE(OP_DEF_GLOBAL) {  // a function declaration of a script (b: of an eval, which leaves it deletable)
        Str* name = as_str(code->consts[in.a]);
        Prop* p = find_own(global, name);
        if (!p) add_prop(global, name, sp[-1], in.b ? P_DATA : P_WRITABLE | P_ENUM);
        else if (p->flags & P_CONFIG) p->v = sp[-1], p->flags = in.b ? P_DATA : P_WRITABLE | P_ENUM;
        else p->v = sp[-1];
        sp--;
        break;
      }
      CASE(OP_GDECL) CHECK(global_decl(as_str(code->consts[in.a]), in.b)); break;
      CASE(OP_INIT_LEX) find_own(lexicals, as_str(code->consts[in.a]))->v = *--sp; break;
      CASE(OP_DELETE_GLOBAL) {
        Str* name = as_str(code->consts[in.a]);
        bool gone = false;
        if (!find_own(lexicals, name)) {
          CHECK(delete_prop(global, key_atom(name), gone));
        }
        *sp++ = Value::boolean(gone);
        break;
      }
      CASE(OP_DECL_GLOBAL) {
        Str* name = as_str(code->consts[in.a]);
        if (!find_own(global, name)) add_prop(global, name, Value(), P_DATA);
        break;
      }
      CASE(OP_TYPEOF_GLOBAL) {
        Value v;
        if (Prop* lx = find_own(lexicals, as_str(code->consts[in.a]))) {
          if (lx->v.is_uninit()) {
            throw_error("ReferenceError", "Cannot access '%s' before initialization", utf16_to_utf8(as_str(code->consts[in.a])->s).c_str());
            goto do_throw;
          }
          v = lx->v;
        } else {
          CHECK(get_prop(ov(global), key_atom(as_str(code->consts[in.a])), v) >= 0);
        }
        *sp++ = sv(type_atom(*this, v));
        break;
      }

      // ---- properties ----
      HOT(OP_GET_PROP) {
        if (lsp[-1].t == T_OBJ) {
          const Prop* p = cached_prop(as_obj(lsp[-1]), as_str(code->consts[in.a]), ip);
          if (p && !(p->flags & P_ACCESSOR)) {
            copy_to(lsp[-1], p->v);
            HNEXT;
          }
          if (is_array_length(*this, as_obj(lsp[-1]), code->consts[in.a].p)) {
            const double n = static_cast<double>(static_cast<const Array*>(as_obj(lsp[-1]))->elems.size());
            lsp[-1].t = T_NUM;
            lsp[-1].n = n;
            HNEXT;
          }
        }
        Value b = lsp[-1], out, getter;
        if (b.t == T_OBJ && get_named(as_obj(b), as_str(code->consts[in.a]), const_cast<Ins*>(pc - 1), out)) {
          lsp[-1] = out;
          HNEXT;
        }
        if (b.t == T_STR && code->consts[in.a].p == a_length) {
          lsp[-1] = Value::number(static_cast<double>(as_str(b)->s.size()));
          HNEXT;
        }
        int r = HS->get_prop(b, key_atom(as_str(code->consts[in.a])), out, &getter);
        HCHECK(r >= 0);
        if (r == 2) {
          lsp[-1] = getter;
          *lsp++ = b;
          HCHECK(do_call(0, R_NORMAL, false, Value()));
          goto reload;
        }
        lsp[-1] = out;
        HNEXT;
      }
      HOT(OP_GET_ELEM) {
        if (elem_to(lsp[-2], lsp[-2], lsp[-1])) {
          lsp--;
          HNEXT;
        }
        Value b = lsp[-2], kv = lsp[-1], out, getter;
        if (b.t == T_OBJ && kv.t == T_NUM && as_obj(b)->cls == C_TYPEDARRAY) {
          std::uint32_t i;
          if (is_index_num(kv.n, i)) {
            if (!ta_get_index(*this, as_obj(b), i, out)) out = Value();
            lsp[-2] = out;
            lsp--;
            HNEXT;
          }
        }
        if (b.is_nullish()) {
          HS->throw_type("Cannot read properties of %s (reading '%s')", b.t == T_NULL ? "null" : "undefined", inspect(kv, 0).c_str());
          goto do_throw;
        }
        Key k;
        HCHECK(HS->to_key(kv, k));
        int r = HS->get_prop(b, k, out, &getter);
        HCHECK(r >= 0);
        if (r == 2) {
          lsp[-2] = getter;
          lsp[-1] = b;
          HCHECK(do_call(0, R_NORMAL, false, Value()));
          goto reload;
        }
        lsp[-2] = out;
        lsp--;
        HNEXT;
      }
      HOT(OP_PUT_PROP)  // SET_PROP; POP
        if (lsp[-2].t == T_OBJ) {
          Prop* p = cached_prop(as_obj(lsp[-2]), as_str(code->consts[in.a]), ip);
          if (p && (p->flags & (P_ACCESSOR | P_WRITABLE)) == P_WRITABLE) {
            copy_to(p->v, lsp[-1]);
            lsp -= 2;
            pc++;
            HNEXT;
          }
        }
        // falls through
      HOT(OP_SET_PROP) {
        Value b = lsp[-2], v = lsp[-1], setter;
        if (b.t == T_OBJ && set_named(as_obj(b), as_str(code->consts[in.a]), const_cast<Ins*>(pc - 1), v)) {
          lsp[-2] = v;
          lsp--;
          HNEXT;
        }
        if (b.t == T_OBJ && add_named(as_obj(b), as_str(code->consts[in.a]), v)) {
          lsp[-2] = v;
          lsp--;
          HNEXT;
        }
        strict_put = code->strict;
        int r = HS->put_prop(b, key_atom(as_str(code->consts[in.a])), v, &setter);
        HCHECK(r >= 0);
        lsp[-2] = v;
        if (r == 2) {
          lsp[-1] = setter;
          *lsp++ = b;
          *lsp++ = v;
          HCHECK(do_call(1, R_DISCARD, false, Value()));
          goto reload;
        }
        lsp--;
        HNEXT;
      }
      HOT(OP_SET_ELEM) {
        if (elem_from(*this, lsp[-3], lsp[-2], lsp[-1])) {
          if (pc->op == OP_POP) {
            pc++;
            lsp -= 3;
          } else {
            copy_to(lsp[-3], lsp[-1]);
            lsp -= 2;
          }
          HNEXT;
        }
        Value b = lsp[-3], kv = lsp[-2], v = lsp[-1], setter;
        if (b.t == T_OBJ && kv.t == T_NUM) {
          std::uint32_t i;
          if (is_index_num(kv.n, i) && elem_add(*this, as_obj(b), i, v)) {
            lsp[-3] = v;
            lsp -= 2;
            HNEXT;
          }
        }
        if (b.t == T_OBJ && kv.t == T_NUM && v.t == T_NUM && as_obj(b)->cls == C_TYPEDARRAY && !static_cast<TypedArrayObj*>(as_obj(b))->buf->immutable) {
          std::uint32_t i;
          if (is_index_num(kv.n, i)) {  // a number converts without running JavaScript; past the end nothing is stored
            HCHECK(ta_put_index(*this, as_obj(b), i, v));
            lsp[-3] = v;
            lsp -= 2;
            HNEXT;
          }
        }
        if (b.is_nullish()) {
          HS->throw_type("Cannot set properties of %s (setting '%s')", b.t == T_NULL ? "null" : "undefined", inspect(kv, 0).c_str());
          goto do_throw;
        }
        Key k;
        HCHECK(HS->to_key(kv, k));
        strict_put = code->strict;
        int r = HS->put_prop(b, k, v, &setter);
        HCHECK(r >= 0);
        lsp[-3] = v;
        if (r == 2) {
          lsp[-2] = setter;
          lsp[-1] = b;
          *lsp++ = v;
          HCHECK(do_call(1, R_DISCARD, false, Value()));
          goto reload;
        }
        lsp -= 2;
        HNEXT;
      }
      HOT(OP_GET_METHOD) {
        if (lsp[-1].t == T_OBJ) {
          const Prop* p = cached_prop(as_obj(lsp[-1]), as_str(code->consts[in.a]), ip);
          if (p && !(p->flags & P_ACCESSOR)) {
            copy_to(*lsp, lsp[-1]);
            copy_to(lsp[-1], p->v);
            lsp++;
            HNEXT;
          }
        }
        Value b = lsp[-1], out;
        Object* from = b.t == T_OBJ ? as_obj(b) : b.t == T_STR ? string_proto : nullptr;
        if (!from || !get_named(from, as_str(code->consts[in.a]), const_cast<Ins*>(pc - 1), out))
          HCHECK(HS->get_prop(b, key_atom(as_str(code->consts[in.a])), out) >= 0);
        lsp[-1] = out;
        *lsp++ = b;
        HNEXT;
      }
      HOT(OP_GET_METHOD_ELEM) {
        Value m;
        if (elem_to(m, lsp[-2], lsp[-1])) {
          copy_to(lsp[-1], lsp[-2]);
          copy_to(lsp[-2], m);
          HNEXT;
        }
        sp = lsp;
        f->pc = pc;
        Value b = sp[-2], out;
        if (b.is_nullish()) {
          throw_type("Cannot read properties of %s (reading '%s')", b.t == T_NULL ? "null" : "undefined", inspect(sp[-1], 0).c_str());
          goto do_throw;
        }
        Key k;
        CHECK(to_key(sp[-1], k));
        CHECK(get_prop(b, k, out) >= 0);
        sp[-2] = out;
        sp[-1] = b;
        NEXT;
      }
      HOT_AS(OP_DELETE_PROP, OP_DELETE_ELEM)
      CASE(OP_DELETE_ELEM) {
        Key k;
        Value b;
        if (in.op == OP_DELETE_PROP) {
          k = key_atom(as_str(code->consts[in.a]));
          b = sp[-1];
        } else {
          b = sp[-2];
          CHECK(to_key(sp[-1], k));
          sp--;
        }
        if (b.is_nullish()) {
          throw_type("Cannot convert undefined or null to object");
          goto do_throw;
        }
        bool ok = true;
        if (b.t == T_OBJ) CHECK(delete_prop(as_obj(b), k, ok));
        if (!ok && code->strict) {
          throw_type("Cannot delete property '%s' of %s", inspect(key_value(k), 0).c_str(), inspect(b, 1).c_str());
          goto do_throw;
        }
        sp[-1] = Value::boolean(ok);
        break;
      }
      HOT_AS(OP_GET_SUPER, OP_GET_SUPER_METHOD)
      CASE(OP_GET_SUPER_METHOD) {
        Object* home = f->fn->home;
        if (f->thisv.is_uninit()) {
          tdz(*this, code, 0);
          goto do_throw;
        }
        Value out;
        if (home && !home->proto) {
          throw_type("Cannot read properties of null (reading '%s')", utf16_to_utf8(as_str(code->consts[in.a])->s).c_str());
          goto do_throw;
        }
        if (home) CHECK(get_from(home->proto, key_atom(as_str(code->consts[in.a])), f->thisv, out) >= 0);
        *sp++ = out;
        if (in.op == OP_GET_SUPER_METHOD) *sp++ = f->thisv;
        break;
      }

      CASE(OP_SUPER_BASE) {  // undefined where there is no home object
        Object* home = f->fn->home;
        if (f->thisv.is_uninit()) {
          tdz(*this, code, 0);
          goto do_throw;
        }
        *sp++ = !home ? Value() : home->proto ? ov(home->proto) : Value::null();
        break;
      }
      CASE(OP_GET_SUPER_ELEM) {  // [base, key]
        Key k;
        Object* from = sp[-2].t == T_OBJ ? as_obj(sp[-2]) : nullptr;
        if (sp[-2].is_null()) {
          throw_type("Cannot read properties of null");
          goto do_throw;
        }
        CHECK(to_key(sp[-1], k));
        Value out;
        if (from) CHECK(get_from(from, k, f->thisv, out) >= 0);
        sp--;
        sp[-1] = out;
        break;
      }
      HOT_AS(OP_SET_SUPER, OP_SET_SUPER_ELEM)
      CASE(OP_SET_SUPER_ELEM) {
        // [base, value] or [base, key, value]: a setter found from the base runs on `this`; else `this` gets the value
        Key k;
        Value v = sp[-1], base = sp[in.op == OP_SET_SUPER ? -2 : -3];
        Object* from = base.t == T_OBJ ? as_obj(base) : nullptr;
        if (base.is_null()) {
          throw_type("Cannot set properties of null");
          goto do_throw;
        }
        if (in.op == OP_SET_SUPER) k = key_atom(as_str(code->consts[in.a]));
        else CHECK(to_key(sp[-2], k));
        bool done = false;
        for (Object* p = from; p && !done; p = p->proto) {
          if (p->is_proxy) {  // the rest is its set trap's
            Value extra[3] = {key_value(k), v, f->thisv}, took;
            CHECK(px_call(p, "pxSet", extra, 3, took));
            if (!truthy(took) && code->strict) {
              throw_type("'set' on proxy: the trap returned a falsish value");
              goto do_throw;
            }
            done = true;
            break;
          }
          Value cur;
          std::uint8_t fl = 0;
          int have = get_own(p, k, cur, &fl);
          CHECK(have >= 0);
          if (!have) continue;
          done = true;
          if (have == 2) {
            Value fn = static_cast<Accessor*>(cur.p)->set, ignored;
            if (is_callable(fn)) CHECK(call(fn, f->thisv, &v, 1, ignored));
            else if (code->strict) {
              throw_type("Cannot set a super property which has only a getter");
              goto do_throw;
            }
          } else if (!(fl & P_WRITABLE)) {
            if (code->strict) {
              throw_type("Cannot assign to a read only super property");
              goto do_throw;
            }
          } else {
            done = false;
            break;
          }
        }
        if (!done) {
          if (f->thisv.t == T_OBJ) {
            Value cur;
            std::uint8_t fl = 0;
            int have = get_own(as_obj(f->thisv), k, cur, &fl);
            if (have == 1 && (fl & P_WRITABLE)) CHECK(define_own(as_obj(f->thisv), k, v, fl));
            else if (!have && as_obj(f->thisv)->extensible) CHECK(define_own(as_obj(f->thisv), k, v, P_DATA));
            else if (code->strict) {
              throw_type("Cannot assign to a read only property through super");
              goto do_throw;
            }
          }
        }
        sp -= in.op == OP_SET_SUPER ? 1 : 2;
        sp[-1] = v;
        break;
      }
      CASE(OP_PUSH_NEW_TARGET) *sp++ = f->new_target; break;

      // ---- operators ----
      HOT(OP_ADD)
        if (lsp[-2].t == T_NUM && lsp[-1].t == T_NUM) {
          lsp[-2].n += lsp[-1].n;
          lsp--;
        } else {
          HCHECK(add_slow(*this));
        }
        HNEXT;
      HOT(OP_SUB)
        if (lsp[-2].t == T_NUM && lsp[-1].t == T_NUM) {
          lsp[-2].n -= lsp[-1].n;
          lsp--;
        } else {
          HCHECK(arith(*this, in.op));
        }
        HNEXT;
      HOT(OP_MUL)
        if (lsp[-2].t == T_NUM && lsp[-1].t == T_NUM) {
          lsp[-2].n *= lsp[-1].n;
          lsp--;
        } else {
          HCHECK(arith(*this, in.op));
        }
        HNEXT;
      HOT(OP_DIV)
        if (lsp[-2].t == T_NUM && lsp[-1].t == T_NUM) {
          lsp[-2].n /= lsp[-1].n;
          lsp--;
        } else {
          HCHECK(arith(*this, in.op));
        }
        HNEXT;
      HOT(OP_MOD)
        if (lsp[-2].t == T_NUM && lsp[-1].t == T_NUM) {
          double x = lsp[-2].n, y = lsp[-1].n;
          lsp[-2].n = js_mod(x, y);
          lsp--;
        } else {
          HCHECK(arith(*this, in.op));
        }
        HNEXT;
      HOT(OP_POW) HCHECK(arith(*this, in.op)); HNEXT;
#define NFCAST_JS_BITOP(OP, EXPR)                             \
  HOT(OP)                                                    \
    if (lsp[-2].t == T_NUM && lsp[-1].t == T_NUM) {             \
      std::int32_t x = num_to_int32(lsp[-2].n), y = num_to_int32(lsp[-1].n); \
      lsp[-2].n = EXPR;                                        \
      lsp--;                                                   \
    } else {                                                  \
      HCHECK(bitop(*this, in.op));                             \
    }                                                         \
    HNEXT;
      NFCAST_JS_BITOP(OP_BAND, x & y)
      NFCAST_JS_BITOP(OP_BOR, x | y)
      NFCAST_JS_BITOP(OP_BXOR, x ^ y)
      NFCAST_JS_BITOP(OP_SHL, static_cast<std::int32_t>(static_cast<std::uint32_t>(x) << (y & 31)))
      NFCAST_JS_BITOP(OP_SHR, x >> (y & 31))
      NFCAST_JS_BITOP(OP_USHR, static_cast<std::uint32_t>(x) >> (y & 31))
#undef NFCAST_JS_BITOP
      HOT_AS(OP_EQ, OP_NE)
      HOT(OP_NE) {
        if (lsp[-2].t == T_NUM && lsp[-1].t == T_NUM) {
          lsp[-2] = Value::boolean((lsp[-2].n == lsp[-1].n) == (in.op == OP_EQ));
          lsp--;
          HNEXT;
        }
        bool r;
        HCHECK(loose_equals(lsp[-2], lsp[-1], r));
        lsp[-2] = Value::boolean(r == (in.op == OP_EQ));
        lsp--;
        HNEXT;
      }
      HOT_AS(OP_SEQ, OP_SNE)
      HOT(OP_SNE)
      {
        const Value &x = lsp[-2], &y = lsp[-1];
        const bool r = (x.t == T_NUM && y.t == T_NUM ? x.n == y.n : x.t == y.t && (x.t == T_UNDEF || strict_equals(x, y))) == (in.op == OP_SEQ);
        lsp -= 2;
        if (pc->op == OP_JMP_F) {
          pc = r ? pc + 1 : code->code.data() + pc->a;
          HGC_POLL();
          HNEXT;
        }
        *lsp++ = Value::boolean(r);
        HNEXT;
      }
      HOT_AS(OP_LT, OP_LE)
      HOT_AS(OP_LE, OP_GT)
      HOT_AS(OP_GT, OP_GE)
      HOT(OP_GE)
        if (lsp[-2].t == T_NUM && lsp[-1].t == T_NUM) {
          double x = lsp[-2].n, y = lsp[-1].n;
          lsp[-2] = Value::boolean(in.op == OP_LT ? x < y : in.op == OP_LE ? x <= y : in.op == OP_GT ? x > y : x >= y);
          lsp--;
        } else {
          HCHECK(compare(*this, in.op));
        }
        HNEXT;
      CASE(OP_IN) {
        if (sp[-1].t == T_OBJ && sp[-2].t == T_NUM && as_obj(sp[-1])->cls == C_ARRAY && !as_obj(sp[-1])->is_proxy) {
          Array* arr = static_cast<Array*>(as_obj(sp[-1]));
          std::uint32_t idx;
          if (is_index_num(sp[-2].n, idx) && idx < arr->elems.size() && !arr->elems[idx].is_uninit()) {  // an element that is there
            sp[-2] = Value::boolean(true);
            sp--;
            break;
          }
        }
        if (sp[-1].t != T_OBJ) {
          throw_type("Cannot use 'in' operator to search for '%s' in %s", inspect(sp[-2], 0).c_str(), inspect(sp[-1], 1).c_str());
          goto do_throw;
        }
        Key k;
        CHECK(to_key(sp[-2], k));
        int has = has_prop3(as_obj(sp[-1]), k);
        CHECK(has >= 0);
        sp[-2] = Value::boolean(has != 0);
        sp--;
        break;
      }
      CASE(OP_INSTANCEOF) {
        bool r;
        CHECK(instance_of(sp[-2], sp[-1], r));
        sp[-2] = Value::boolean(r);
        sp--;
        break;
      }
      HOT(OP_NOT) lsp[-1] = Value::boolean(!truth(*this, lsp[-1])); HNEXT;
      HOT_AS(OP_NEG, OP_PLUS)
      HOT_AS(OP_PLUS, OP_INC)
      HOT_AS(OP_INC, OP_DEC)
      HOT_AS(OP_DEC, OP_TONUM)
      HOT(OP_TONUM) {
        double d;
        if (lsp[-1].t == T_NUM) {
          d = lsp[-1].n;
        } else if (in.op == OP_PLUS) {
          HCHECK(to_number(lsp[-1], d));
        } else {
          Value nv;
          HCHECK(to_numeric(lsp[-1], nv));
          if (nv.t == T_BIGINT) {
            if (in.op != OP_TONUM) HCHECK(bigint_unary(in.op, nv, nv));
            lsp[-1] = nv;
            HNEXT;
          }
          d = nv.n;
        }
        lsp[-1] = Value::number(in.op == OP_NEG ? -d : in.op == OP_INC ? d + 1 : in.op == OP_DEC ? d - 1 : d);
        HNEXT;
      }
      HOT(OP_BNOT) {
        if (lsp[-1].t == T_NUM) {
          lsp[-1].n = ~num_to_int32(lsp[-1].n);
          HNEXT;
        }
        std::int32_t i;
        Value nv;
        HCHECK(to_numeric(lsp[-1], nv));
        if (nv.t == T_BIGINT) {
          HCHECK(bigint_unary(OP_BNOT, nv, nv));
          lsp[-1] = nv;
          HNEXT;
        }
        HCHECK(to_int32(nv, i));
        lsp[-1] = Value::number(~i);
        HNEXT;
      }
      CASE(OP_TYPEOF) sp[-1] = sv(type_atom(*this, sp[-1])); break;
      CASE(OP_CONCAT) {  // the strings of a template
        std::size_t n = 0;
        for (int i = in.a; i > 0; i--) n += as_str(sp[-i])->s.size();
        if (n > kMaxStr) {
          throw_error("RangeError", "Invalid string length");
          goto do_throw;
        }
        std::u16string out;
        out.reserve(n);
        for (int i = in.a; i > 0; i--) out += as_str(sp[-i])->s.get();
        sp -= in.a - 1;
        sp[-1] = sv(new_str(std::move(out)));
        break;
      }
      CASE(OP_TOSTR) {
        Str* s;
        if (sp[-1].t != T_STR) {
          CHECK(to_str(sp[-1], s));
          sp[-1] = sv(s);
        }
        break;
      }

      // ---- control ----
      HOT(OP_JMP)
        pc = code->code.data() + in.a;
        HGC_POLL();
        HNEXT;
      HOT(OP_JMP_F) {
        Value c = *--lsp;
        if (!truth(*this, c)) pc = code->code.data() + in.a;
        HGC_POLL();
        HNEXT;
      }
      HOT(OP_JMP_T) {
        Value c = *--lsp;
        if (truth(*this, c)) pc = code->code.data() + in.a;
        HGC_POLL();
        HNEXT;
      }
      HOT_AS(OP_JF_LT, OP_JF_LE)
      HOT_AS(OP_JF_LE, OP_JF_GT)
      HOT_AS(OP_JF_GT, OP_JF_GE)
      HOT(OP_JF_GE) {
        bool r;
        if (lsp[-2].t == T_NUM && lsp[-1].t == T_NUM) {
          double x = lsp[-2].n, y = lsp[-1].n;
          r = in.op == OP_JF_LT ? x < y : in.op == OP_JF_LE ? x <= y : in.op == OP_JF_GT ? x > y : x >= y;
          lsp -= 2;
        } else {
          HCHECK(compare(*this, OP_LT + (in.op - OP_JF_LT)));
          r = truthy(*--lsp);
        }
        if (!r) pc = code->code.data() + in.a;
        HGC_POLL();
        HNEXT;
      }
      HOT(OP_TO_KEY)  // [base, key]: an object key becomes its property key (a null base throws first, at the read)
        if (lsp[-1].t == T_OBJ && !lsp[-2].is_nullish()) {
          Key k;
          HCHECK(HS->to_key(lsp[-1], k));
          lsp[-1] = key_value(k);
        }
        HNEXT;
      HOT(OP_INC_JMP) {  // INC_LOCAL; JMP, back to a loop's condition mostly: `i < n` of two locals is looked at here too
        Value& slot = base[in.a];
        if (slot.t == T_NUM) {
          slot.n += in.b;
          pc = code->code.data() + pc->a;
          HGC_POLL();
          if (pc->op == OP_LOCALS_JF_LT) {
            const Value &x = base[pc->a], &y = base[pc[1].a];
            if (x.t == T_NUM && y.t == T_NUM) pc = x.n < y.n ? pc + 3 : code->code.data() + pc[2].a;
          }
          HNEXT;
        }
      }
      // falls through
      HOT_AS(OP_INC_LOCAL, OP_INC_CELL)
      HOT(OP_INC_CELL) {
        Value& slot = in.op != OP_INC_CELL ? base[in.a] : static_cast<Cell*>(base[in.a].p)->v;
        if (slot.t == T_NUM) {
          slot.n += in.b;
          HNEXT;
        }
        Value nv;
        HCHECK(to_numeric(slot, nv));
        if (nv.t == T_BIGINT) HCHECK(bigint_unary(in.b > 0 ? OP_INC : OP_DEC, nv, nv));
        else nv = Value::number(nv.n + in.b);
        (in.op != OP_INC_CELL ? base[in.a] : static_cast<Cell*>(base[in.a].p)->v) = nv;
        HNEXT;
      }
      HOT(OP_JMP_F_KEEP)
        if (!truth(*this, lsp[-1])) pc = code->code.data() + in.a;
        else lsp--;
        HNEXT;
      HOT(OP_JMP_T_KEEP)
        if (truth(*this, lsp[-1])) pc = code->code.data() + in.a;
        else lsp--;
        HNEXT;
      HOT(OP_JMP_NN_KEEP)
        if (!lsp[-1].is_nullish()) pc = code->code.data() + in.a;
        else lsp--;
        HNEXT;
      CASE(OP_OPT_JMP)
        if (sp[-1 - in.b].is_nullish()) {
          sp -= in.b;
          sp[-1] = Value();
          pc = code->code.data() + in.a;
        }
        break;

      // ---- calls ----
      CASE(OP_DIRECT_EVAL) {
        // eval(...) as written: when the callee is the intrinsic eval and the argument a string, the code runs here, in
        // the caller's scope; any other callee is an ordinary call.
        int n = in.a;
        if (n < 0) {
          n = spread_args(*this);
          CHECK(n >= 0);
        }
        Value callee = sp[-n - 2];
        if (callee.t == T_OBJ && as_obj(callee) == eval_fn && n >= 1 && sp[-n].t == T_STR) {
          FuncProto::EvalSite& site = code->eval_sites[in.b];
          FuncProto* p;
          auto known = site.cache.find(as_str(sp[-n])->s.str());  // EVAL_CACHE
          if (known != site.cache.end()) {
            p = known->second;
          } else {
            bool keep;
            p = compile_eval(utf16_to_utf8(as_str(sp[-n])->s), code, site, keep);
            CHECK(p);
            if (keep) {
              if (site.cache.size() >= 64) site.cache.clear();
              site.cache.emplace(as_str(sp[-n])->s.get(), p);
            }
          }
          Function* fn = new_closure(p);
          for (const UpvalDesc& u : p->upvals) {
            const UpvalDesc& w = site.where[u.index];
            fn->upvals.push_back(w.from_local ? static_cast<Cell*>(base[w.index].p) : f->fn->upvals[w.index]);
          }
          fn->bound_this = f->thisv;
          fn->home = f->fn->home;
          if (!f->new_target.is_undefined()) fn->bound_args.push_back(f->new_target);
          sp -= n + 2;
          *sp++ = ov(fn);
          *sp++ = Value();
          CHECK(do_call(0, R_NORMAL, false, Value()));
          goto reload;
        }
        if (!is_callable(callee)) {
          throw_type("eval is not a function");
          goto do_throw;
        }
        CHECK(do_call(n, R_NORMAL, false, Value()));
        goto reload;
      }
      HOT(OP_CALL) {
        // PLAIN_CALL: a function with nothing to set up but its frame; do_call has every other kind
        Value* argv = lsp - in.a;
        Value callee = argv[-2];
        f->pc = pc;
        if (callee.t == T_OBJ && as_obj(callee)->cls == C_FUNCTION) {
          Function* fn = static_cast<Function*>(as_obj(callee));
          FuncProto* p = fn->code;
          bool arrow = fn->fkind == F_ARROW;
          if ((arrow ? fn->bound_args.empty() : fn->fkind == F_NORMAL || fn->fkind == F_METHOD) && p->plain &&
              fp < deepest && argv + p->need <= stack_end &&
              (arrow || p->strict || argv[-1].t == T_OBJ || argv[-1].is_nullish())) {
            for (int i = in.a < p->nparams ? in.a : p->nparams; i < p->nlocals; i++) argv[i] = Value();
            Frame* nf = ++fp;
            nf->fn = fn;
            nf->code = p;
            nf->pc = p->code.data();
            nf->base = argv;
            if (arrow) nf->thisv = fn->bound_this;
            else if (p->strict || argv[-1].t == T_OBJ) copy_to(nf->thisv, argv[-1]);
            else nf->thisv = ov(global);
            nf->new_target = Value();
            nf->rk = R_NORMAL;
            nf->construct = nf->entry = nf->is_gen = false;
            nf->aux = 0;
            nf->gen = nullptr;
            f = nf;
            pc = nf->pc;
            base = argv;
            code = p;
            lsp = argv + p->nlocals;
            HGC_POLL();
            HNEXT;
          }
        }
        sp = lsp;
        goto call_any;
      }
      HOT_AS(OP_CALL_SPREAD, OP_NEW_SPREAD)
      HOT_AS(OP_NEW_SPREAD, OP_NEW)
      CASE(OP_NEW)
      call_any : {
        int n = in.a;
        if (in.op == OP_CALL_SPREAD || in.op == OP_NEW_SPREAD) {
          n = spread_args(*this);
          CHECK(n >= 0);
        }
        bool is_new = in.op == OP_NEW || in.op == OP_NEW_SPREAD;
        Value callee = sp[-n - 2];
        if (in.op == OP_CALL && enter_plain(callee, n)) goto reload;
        if (!is_callable(callee)) {
          std::string what = in.b ? utf16_to_utf8(as_str(code->consts[in.b - 1])->s) : inspect(callee, 1);
          throw_type("%s is not a %s", what.c_str(), is_new ? "constructor" : "function");
          goto do_throw;
        }
        CHECK(do_call(n, R_NORMAL, is_new, is_new ? callee : Value()));
        goto reload;
      }
      CASE(OP_SUPER_PARENT) {  // what super(...) calls, taken before the arguments; b: in an arrow function or eval of the constructor, which is on top
        Object* ctor = in.b ? as_obj(*--sp) : f->fn;
        *sp++ = ctor->proto ? ov(ctor->proto) : Value::null();
        break;
      }
      HOT_AS(OP_SUPER_CALL, OP_SUPER_CALL_SPREAD)
      CASE(OP_SUPER_CALL_SPREAD) {
        int n = in.a;
        if (in.op == OP_SUPER_CALL_SPREAD) {
          n = spread_args(*this);
          CHECK(n >= 0);
        }
        Value parent = sp[-n - 1];
        if (!is_constructor(*this, parent)) {
          throw_type("Super constructor %s of anonymous class is not a constructor", inspect(parent, 1).c_str());
          goto do_throw;
        }
        if (sp + 12 > stack_end) {
          stack_overflow(*this);
          goto do_throw;
        }
        for (int i = 1; i <= n; i++) sp[1 - i] = sp[-i];
        sp++;
        sp[-n - 1] = Value();
        CHECK(do_call(n, R_SUPER, true, f->new_target));
        goto reload;
      }
      HOT(OP_RETURN_UNDEF)
        *lsp++ = Value();
        goto do_return_value;
      HOT(OP_RETURN)
      do_return_value : {
        --lsp;
        if (f->plain_return()) {  // back to the caller's frame, in the loop
          copy_to(base[-2], *lsp);
          lsp = base - 1;
          f = --fp;
          pc = f->pc;
          base = f->base;
          code = f->code;
          HGC_POLL();
          HNEXT;
        }
        rv = *lsp;
        sp = lsp;
        f->pc = pc;
      }
      do_return : {
        if (f->construct && !construct_result(f, rv)) goto do_throw;
        RetKind rk = f->rk;
        int aux = f->aux;
        bool was_entry = f->entry;
        if (f->gen) {
          f->gen->state = G_DONE;
          if (!f->gen->is_async) rv = iter_result(rv, true);
        }
        sp = f->base - 2;
        fp--;
        if (was_entry) {
          *sp++ = rv;
          run_depth--;
          return true;
        }
        CHECK(deliver(*this, rv, rk, aux));
        goto reload;
      }
      CASE(OP_GEN_START) {
        GenObj* g = f->gen;
        g->pc = static_cast<int>(pc - code->code.data());
        g->stack.assign(f->base - 2, sp);
        g->state = G_START;
        Value pv = get_data(f->fn, a_prototype);
        if (pv.t == T_OBJ) g->proto = as_obj(pv);
        RetKind rk = f->rk;
        int aux = f->aux;
        bool was_entry = f->entry;
        sp = f->base - 2;
        fp--;
        if (was_entry) {
          *sp++ = ov(g);
          run_depth--;
          return true;
        }
        CHECK(deliver(*this, ov(g), rk, aux));
        goto reload;
      }
      CASE(OP_YIELD) {
        // b: 1 inside yield* (a: where the expression ends), 2 an await
        GenObj* g = f->gen;
        Value v = *--sp;
        g->pc = static_cast<int>(pc - code->code.data());
        g->stack.assign(f->base - 2, sp);
        std::size_t first = handlers.size();
        while (first > 0 && handlers[first - 1].frame == f) first--;
        for (std::size_t i = first; i < handlers.size(); i++)
          g->handlers.push_back(GenObj::SavedHandler{static_cast<int>(handlers[i].pc - code->code.data()), static_cast<int>(handlers[i].sp - (f->base - 2)), handlers[i].finally});
        handlers.resize(first);
        g->state = G_SUSPENDED;
        g->delegating = in.b & 1;
        g->awaiting = in.b & 2;
        g->yielding = in.b & 4;
        g->delegate_exit = in.a;
        RetKind rk = f->rk;
        int aux = f->aux;
        bool was_entry = f->entry;
        sp = f->base - 2;
        fp--;
        bool raw = (in.b & 1) && g->raw;
        if (!g->is_async && !was_entry && rk == R_FOROF && !raw) {  // a for-of takes the value: no result object to make and read back
          *sp++ = v;
          goto reload;
        }
        if (!g->is_async && !raw) v = iter_result(v, false);
        if (was_entry) {
          *sp++ = v;
          run_depth--;
          return true;
        }
        CHECK(deliver(*this, v, rk, aux));
        goto reload;
      }
      CASE(OP_ITER_OPEN) {
        IterObj* it;
        CHECK(iter_open(sp[-1], it));
        sp[-1] = ov(it);
        break;
      }
      CASE(OP_ITER_STEP) {
        Value v;
        bool done;
        CHECK(iter_next(static_cast<IterObj*>(as_obj(sp[-1 - in.a])), v, done));  // a: what is on the stack above it
        *sp++ = v;
        break;
      }
      CASE(OP_ITER_REST) {
        IterObj* it = static_cast<IterObj*>(as_obj(sp[-1 - in.a]));
        Array* a = new_array();
        *sp++ = ov(a);
        for (;;) {
          Value v;
          bool done;
          CHECK(iter_next(it, v, done));
          if (done) break;
          if (a->elems.size() >= kMaxElems) {
            throw_error("RangeError", "Invalid array length");
            goto do_throw;
          }
          a->elems.push_back(v);
        }
        break;
      }
      CASE(OP_ITER_DONE)
        // b: closing because of the exception below it, and what return() throws is dropped; a generator's return() that
        // passes here (uninit) is no exception
        CHECK(iter_close(sp[-1], in.b != 0 && !sp[-2].is_uninit()));
        sp--;
        break;
      CASE(OP_ITER_CLOSE) CHECK(iter_close(base[in.a], in.b != 0 && !sp[-1].is_uninit())); break;  // b: as in ITER_DONE
      CASE(OP_IS_THROW)  // [what a handler got] -> also whether it is an exception, not a generator's return()
        sp[0] = Value::boolean(!sp[-1].is_uninit());
        sp++;
        break;
      CASE(OP_NEW_REGEX) {
        Value r;
        CHECK(regex_literal(as_str(code->consts[in.a]), as_str(code->consts[in.b]), code->regexes[static_cast<int>(pc - 1 - code->code.data())], r));
        *sp++ = r;
        break;
      }
      CASE(OP_TO_OBJECT) {
        Object* o;
        CHECK(to_object(sp[-1], o));
        sp[-1] = ov(o);
        break;
      }
      CASE(OP_HAS_WITH) {
        // [with object] -> whether a name looked up there is its property (and not listed in its Symbol.unscopables)
        Value w = sp[-1];
        if (w.t != T_OBJ) {  // EVAL_VARS: no eval has declared a variable yet
          sp[-1] = Value::boolean(false);
          break;
        }
        Key k = key_atom(as_str(code->consts[in.a]));
        int found = has_prop3(as_obj(w), k);
        CHECK(found >= 0);
        bool has = found != 0;
        if (in.b) {  // found before: the object stays; strict code throws when it no longer has the name
          if (!has && code->strict) {
            throw_error("ReferenceError", "%s is not defined", utf16_to_utf8(as_str(code->consts[in.a])->s).c_str());
            goto do_throw;
          }
          break;
        }
        if (has) {
          Value un, hidden;
          CHECK(get(w, sym_unscopables, un));
          if (un.t == T_OBJ) {
            CHECK(get_prop(un, k, hidden) >= 0);
            if (truthy(hidden)) has = false;
          }
        }
        sp[-1] = Value::boolean(has);
        break;
      }
      CASE(OP_DECL_EVAR) {
        if (sp[-1].t != T_OBJ) sp[-1] = ov(new_object(nullptr));
        Object* o = as_obj(sp[-1]);
        if (!find_own(o, as_str(code->consts[in.a]))) add_prop(o, as_str(code->consts[in.a]), Value(), P_DATA);
        break;
      }
      CASE(OP_FRAME_THIS) f->thisv = *--sp; break;
      CASE(OP_INIT_THIS) {
        // the object super() made becomes `this`: b 1: the variable is an upvalue
        Value& at = in.b ? f->fn->upvals[in.a]->v : base[in.a].t == T_CELL ? static_cast<Cell*>(base[in.a].p)->v : base[in.a];
        if (!at.is_uninit()) {
          throw_error("ReferenceError", "Super constructor may only be called once");
          goto do_throw;
        }
        at = f->thisv = sp[-1];
        break;
      }
      CASE(OP_GET_HELPER) *sp++ = get_data(generics, as_str(code->consts[in.a])); break;
      CASE(OP_CHECK_ITER_RESULT)
        if (sp[-1].t != T_OBJ) {
          throw_type("Iterator result %s is not an object", inspect(sp[-1], 1).c_str());
          goto do_throw;
        }
        break;
      CASE(OP_DELEGATE) {
        // [delegate, value to send]: its next result's value is left to yield, or the expression ends with it
        f->gen->raw = false;
        Value it = sp[-2], x;
        bool done;
        IterObj* rec = static_cast<IterObj*>(as_obj(it));
        if (rec->mode != IT_USER) {
          CHECK(iter_step(rec, x, done));
        } else {
          f->gen->raw = true;
          Value next = rec->keys[0], r, d;
          it = rec->target;
          CHECK(call(next, it, sp - 1, 1, r));
          if (r.t != T_OBJ) {
            throw_type("Iterator result %s is not an object", inspect(r, 1).c_str());
            goto do_throw;
          }
          CHECK(get(r, a_done, d));
          done = truthy(d);
          x = r;  // passed on as it is; only the last one's value is taken
          if (done) CHECK(get(r, a_value, x));
        }
        if (done) {
          sp[-2] = x;
          sp--;
          pc = code->code.data() + in.a;
        } else {
          sp[-1] = x;
        }
        break;
      }
      CASE(OP_ADELEG_CALL) {
        // [delegate, value, mode] -> [delegate, mode, what to await]
        IterObj* rec = static_cast<IterObj*>(as_obj(sp[-3]));
        Value it = rec->target, v = sp[-2], m, r;
        int mode = static_cast<int>(sp[-1].n);
        if (mode == 0) {
          CHECK(call(rec->keys[0], it, &v, 1, r));
        } else {
          CHECK(get(it, intern_ascii(mode == 1 ? "throw" : "return"), m));
          if (!m.is_nullish()) {
            CHECK(call(m, it, &v, 1, r));
          } else if (mode == 1) {
            // No throw method: the delegate is closed and the protocol violation reported (the helper's promise rejects).
            CHECK(call(get_data(generics, intern_ascii("delegateNoThrow")), Value(), &it, 1, r));
          } else {
            sp[-1] = Value::number(3);  // no return method: the generator returns the awaited value
            r = v;
          }
        }
        sp[-2] = sp[-1];
        sp[-1] = r;
        break;
      }
      CASE(OP_ADELEG_END) {
        // [delegate, mode, result] -> [delegate, value to yield], or [value of the yield* expression] at a
        Value r = sp[-1], d, x;
        int mode = static_cast<int>(sp[-2].n);
        bool ret = mode == 3;
        if (!ret) {
          if (r.t != T_OBJ) {
            throw_type("Iterator result %s is not an object", inspect(r, 1).c_str());
            goto do_throw;
          }
          CHECK(get(r, a_done, d));
          if (truthy(d)) {
            CHECK(get(r, a_value, r));
            if (mode == 2) {
              ret = true;
            } else {
              sp -= 2;
              sp[-1] = r;
              pc = code->code.data() + in.a;
              break;
            }
          }
        }
        if (ret) {
          f->gen->ret = r;
          exc = Value::uninit();
          has_exc = true;
          goto do_throw;
        }
        CHECK(get(r, a_value, x));
        sp--;
        sp[-1] = x;
        break;
      }
      CASE(OP_ADELEG_CAUGHT)
        // [delegate, value yielded, what was thrown] -> [delegate, value, mode]
        if (sp[-1].is_uninit()) {
          sp[-2] = f->gen->ret;
          sp[-1] = Value::number(2);
        } else {
          sp[-2] = sp[-1];
          sp[-1] = Value::number(1);
        }
        break;
      CASE(OP_THROW)
        exc = *--sp;
        has_exc = true;
        goto do_throw;
      CASE(OP_THROW_CONST)
        if (in.b == 2) throw_error("ReferenceError", "Unsupported reference to 'super'");
        else if (in.b) throw_error("ReferenceError", "%s is not defined", utf16_to_utf8(as_str(code->consts[in.a])->s).c_str());
        else throw_type("Assignment to constant variable.");
        goto do_throw;

      // ---- literals ----
      CASE(OP_NEW_OBJECT) *sp++ = ov(new_object(object_proto, in.a)); break;
      CASE(OP_NEW_ARRAY) {
        Array* a = new_array(0);
        a->elems.assign(sp - in.a, sp);
        sp -= in.a;
        *sp++ = ov(a);
        break;
      }
      HOT(OP_ARRAY_PUSH)
        static_cast<Array*>(as_obj(lsp[-2]))->elems.push_back(lsp[-1]);
        lsp--;
        HNEXT;
      CASE(OP_ARRAY_HOLE) static_cast<Array*>(as_obj(sp[-1]))->elems.push_back(Value::uninit()); break;
      CASE(OP_ARRAY_SPREAD)
        if (in.a) {
          Values& from = static_cast<Array*>(as_obj(sp[-1]))->elems;
          Values& to = static_cast<Array*>(as_obj(sp[-2]))->elems;
          to.insert(to.end(), from.begin(), from.end());
        } else {
          CHECK(iterate(sp[-1], static_cast<Array*>(as_obj(sp[-2]))->elems));
        }
        sp--;
        break;
      CASE(OP_TO_ARRAY)
        if (!is_array(sp[-1])) {
          Array* a = new_array(0);
          CHECK(iterate(sp[-1], a->elems));
          sp[-1] = ov(a);
        }
        break;
      CASE(OP_SLICE_FROM) {
        Array* src = static_cast<Array*>(as_obj(sp[-1]));
        Array* a = new_array(0);
        for (std::size_t i = in.a; i < src->elems.size(); i++) a->elems.push_back(src->elems[i].is_uninit() ? Value() : src->elems[i]);
        sp[-1] = ov(a);
        break;
      }
      CASE(OP_INIT_PROP)
        if (!add_known(as_obj(sp[-2]), as_str(code->consts[in.a]), sp[-1])) set_data(as_obj(sp[-2]), as_str(code->consts[in.a]), sp[-1], P_DATA);
        sp--;
        break;
      HOT(OP_INIT_ELEM) {
        if (lsp[-2].t == T_NUM && !in.b && as_obj(lsp[-3])->cls == C_ARRAY) {
          Array* a = static_cast<Array*>(as_obj(lsp[-3]));
          std::uint32_t i;
          if (is_index_num(lsp[-2].n, i) && i < a->elems.size() && !a->is_proxy && !a->sparse && !a->frozen && a->extensible) {
            a->elems[i] = lsp[-1];
            lsp -= 2;
            HNEXT;
          }
        }
        sp = lsp;
        f->pc = pc;
        Key k;
        CHECK(to_key(sp[-2], k));
        if (in.b) name_value(*this, sp[-1], k);
        CHECK(can_define(*this, as_obj(sp[-3]), k));
        CHECK(define_own(as_obj(sp[-3]), k, sp[-1], P_DATA));
        sp -= 2;
        break;
      }
      CASE(OP_DEFINE_MEMBER) {
        Object* target = as_obj(in.b & 4 ? sp[-4] : sp[-3]);
        Key k;
        CHECK(to_key(sp[-2], k));
        Function* fn = static_cast<Function*>(as_obj(sp[-1]));
        if (in.b & 2) fn->home = target;
        // an accessor is named "get k" / "set k"; a method with a computed key is named when the key is known
        if (!fn->materialized && (in.a != 0 || !fn->name || fn->name->s.empty())) fn->name = key_name(k, in.a == 1 ? "get " : in.a == 2 ? "set " : nullptr);
        std::uint8_t fl = P_CONFIG | (in.b & 1 ? P_ENUM : 0);
        if (in.b & 4) CHECK(can_define(*this, target, k));
        if (in.a == 0) {
          CHECK(define_own(target, k, sp[-1], fl | P_WRITABLE));
        } else {
          Value cur;
          Accessor* acc;
          if (get_own(target, k, cur) == 2) {
            acc = static_cast<Accessor*>(cur.p);
          } else {
            acc = new Accessor;
            link(acc, G_ACC);
          }
          (in.a == 1 ? acc->get : acc->set) = sp[-1];
          CHECK(define_own(target, k, mk(T_OBJ, acc), fl | P_ACCESSOR));
        }
        sp -= 2;
        break;
      }
      HOT_AS(OP_OBJ_SPREAD, OP_OBJ_REST)
      CASE(OP_OBJ_REST) {
        // OBJ_SPREAD: [target, source]; OBJ_REST: [source, excluded keys] makes the target.
        bool rest = in.op == OP_OBJ_REST;
        Value srcv = rest ? sp[-2] : sp[-1];
        Object* target = rest ? new_object() : as_obj(sp[-2]);
        std::vector<Key> excluded;
        if (rest)
          for (Value& e : static_cast<Array*>(as_obj(sp[-1]))->elems) {
            Key k;
            CHECK(to_key(e, k));
            excluded.push_back(k);
          }
        if (rest) sp[-1] = ov(target);  // rooted while getters run
        if (srcv.t == T_STR) {  // a string spreads its characters
          Object* boxed;
          CHECK(to_object(srcv, boxed));
          srcv = ov(boxed);
        }
        if (srcv.t == T_OBJ) {
          Values keys;
          bool proxy = as_obj(srcv)->is_proxy;  // asked about each property when its turn comes
          CHECK(own_keys(as_obj(srcv), keys, !proxy, true, true));
          for (Value kv : keys) {
            Key k;
            CHECK(to_key(kv, k));
            bool skip = false;
            for (Key& e : excluded) skip |= e.is_index == k.is_index && (k.is_index ? e.index == k.index : e.atom == k.atom);
            if (skip) continue;
            Value v;
            if (proxy) {
              std::uint8_t fl = 0;
              int have = get_own(as_obj(srcv), k, v, &fl);
              CHECK(have >= 0);
              if (!have || !(fl & P_ENUM)) continue;
            }
            CHECK(get_prop(srcv, k, v) >= 0);
            CHECK(define_own(target, k, v, P_DATA));
          }
        }
        if (rest) sp[-2] = ov(target);
        sp--;
        break;
      }
      CASE(OP_SET_PROTO)
        if (sp[-1].t == T_OBJ) as_obj(sp[-2])->proto = as_obj(sp[-1]);
        else if (sp[-1].is_null()) as_obj(sp[-2])->proto = nullptr;
        sp--;
        break;
      CASE(OP_CHECK_OBJ)
        if (sp[-1].is_nullish()) {
          throw_type("Cannot destructure '%s' as it is %s.", inspect(sp[-1], 0).c_str(), sp[-1].is_null() ? "null" : "undefined");
          goto do_throw;
        }
        break;
      CASE(OP_CLOSURE) {
        Function* fn = make_closure(f, in.a);
        *sp++ = ov(fn);
        NEXT;
      }
      CASE(OP_MAKE_CLASS) {
        Function* ctor = static_cast<Function*>(as_obj(sp[-1]));
        Object* proto_parent = object_proto;
        Object* ctor_parent = function_proto;
        if (in.a) {
          Value sup = sp[-2];
          if (sup.is_null()) {
            proto_parent = nullptr;
          } else {
            if (!is_constructor(*this, sup)) {
              throw_type("Class extends value %s is not a constructor or null", inspect(sup, 1).c_str());
              goto do_throw;
            }
            Value pp;
            CHECK(get(sup, a_prototype, pp));
            // A host's native constructor has no prototype object: its instances are plain objects.
            bool native = static_cast<Function*>(as_obj(sup))->fkind == F_NATIVE && pp.is_undefined() && sup.p != proxy_fn;
            if (native) pp = ov(object_proto);
            if (pp.t != T_OBJ && !pp.is_null()) {
              throw_type("Class extends value does not have valid prototype property %s", inspect(pp, 1).c_str());
              goto do_throw;
            }
            proto_parent = pp.t == T_OBJ ? as_obj(pp) : nullptr;
            ctor_parent = as_obj(sup);
          }
        }
        Object* proto = new_object(proto_parent);
        ctor->proto = ctor_parent;
        if (!ctor->materialized) materialize(ctor);
        add_prop(ctor, a_prototype, ov(proto), 0);
        add_prop(proto, a_constructor, ov(ctor), P_WRITABLE | P_CONFIG);
        ctor->home = proto;
        if (in.a) {
          sp[-2] = ov(ctor);
          sp[-1] = ov(proto);
        } else {
          *sp++ = ov(proto);
        }
        break;
      }

      // ---- classes: private names, fields, static blocks ----
      CASE(OP_NEW_PRIVATE) {
        Symbol* y;
        if (compiling_prelude && next_priv < prelude_privs.size()) {
          y = prelude_privs[next_priv++];
        } else {
          y = new_symbol(as_str(code->consts[in.a]));
          y->priv = true;
          if (compiling_prelude) {
            prelude_privs.push_back(y);
            perm.push_back(y);
            next_priv++;
          }
        }
        *sp++ = mk(T_SYM, y);
        break;
      }
      HOT_AS(OP_GET_PRIVATE, OP_GET_PRIVATE_METHOD)
      CASE(OP_GET_PRIVATE_METHOD) {
        Value b = sp[-2];
        Symbol* y = static_cast<Symbol*>(sp[-1].p);
        Prop* p = b.t == T_OBJ ? find_own(as_obj(b), y) : nullptr;
        if (!p) {
          throw_type("Cannot read private member %s from an object whose class did not declare it", utf16_to_utf8(y->desc->s).c_str());
          goto do_throw;
        }
        Value v = p->v;
        if (p->flags & P_ACCESSOR) {
          Value getter = static_cast<Accessor*>(v.p)->get;
          if (!is_callable(getter)) {
            throw_type("'%s' was defined without a getter", utf16_to_utf8(y->desc->s).c_str());
            goto do_throw;
          }
          if (in.op == OP_GET_PRIVATE) {
            sp[-2] = getter;
            sp[-1] = b;
            CHECK(do_call(0, R_NORMAL, false, Value()));
            goto reload;
          }
          CHECK(call(getter, b, nullptr, 0, v));
        }
        if (in.op == OP_GET_PRIVATE) {
          sp[-2] = v;
          sp--;
        } else {
          sp[-2] = v;
          sp[-1] = b;
        }
        break;
      }
      CASE(OP_SET_PRIVATE) {
        Value b = sp[-3], v = sp[-1];
        Symbol* y = static_cast<Symbol*>(sp[-2].p);
        Prop* p = b.t == T_OBJ ? find_own(as_obj(b), y) : nullptr;
        if (!p) {
          throw_type("Cannot write private member %s to an object whose class did not declare it", utf16_to_utf8(y->desc->s).c_str());
          goto do_throw;
        }
        sp[-3] = v;
        if (p->flags & P_ACCESSOR) {
          Value setter = static_cast<Accessor*>(p->v.p)->set;
          if (!is_callable(setter)) {
            throw_type("'%s' was defined without a setter", utf16_to_utf8(y->desc->s).c_str());
            goto do_throw;
          }
          sp[-2] = setter;
          sp[-1] = b;
          *sp++ = v;
          CHECK(do_call(1, R_DISCARD, false, Value()));
          goto reload;
        }
        if (!(p->flags & P_WRITABLE)) {
          throw_type("Private method '%s' is not writable", utf16_to_utf8(y->desc->s).c_str());
          goto do_throw;
        }
        p->v = v;
        sp -= 2;
        break;
      }
      CASE(OP_HAS_PRIVATE) {
        if (sp[-1].t != T_OBJ) {
          throw_type("Cannot use 'in' operator to search for a private field in %s", inspect(sp[-1], 1).c_str());
          goto do_throw;
        }
        sp[-2] = Value::boolean(find_own(as_obj(sp[-1]), sp[-2].p) != nullptr);
        sp--;
        break;
      }
      CASE(OP_DEFINE_PRIVATE) {
        // [object, name, value]; a: 0 a field, 1 a method, 2 a getter, 3 a setter
        Symbol* y = static_cast<Symbol*>(sp[-2].p);
        if (sp[-3].t != T_OBJ) {
          throw_type("Cannot define private member %s on a value that is not an object", utf16_to_utf8(y->desc->s).c_str());
          goto do_throw;
        }
        Object* o = as_obj(sp[-3]);
        Prop* p = find_own(o, y);
        if (!p && !o->extensible) {
          throw_type("Cannot define private member %s on an object that is not extensible", utf16_to_utf8(y->desc->s).c_str());
          goto do_throw;
        }
        if (in.b & 1) static_cast<Function*>(as_obj(sp[-1]))->home = o;
        if (in.a >= 2) {
          Accessor* acc;
          if (p && (p->flags & P_ACCESSOR) && !is_callable(in.a == 2 ? static_cast<Accessor*>(p->v.p)->get : static_cast<Accessor*>(p->v.p)->set)) {
            acc = static_cast<Accessor*>(p->v.p);
          } else if (p) {
            throw_type("Cannot initialize %s twice on the same object", utf16_to_utf8(y->desc->s).c_str());
            goto do_throw;
          } else {
            acc = new Accessor;
            link(acc, G_ACC);
            add_prop(o, y, mk(T_OBJ, acc), P_ACCESSOR);
          }
          (in.a == 2 ? acc->get : acc->set) = sp[-1];
        } else {
          if (p) {
            throw_type("Cannot initialize %s twice on the same object", utf16_to_utf8(y->desc->s).c_str());
            goto do_throw;
          }
          add_prop(o, y, sp[-1], in.a == 0 ? P_WRITABLE : 0);
        }
        sp -= 3;
        break;
      }
      CASE(OP_INIT_FIELDS)
        if (Object* fields = (in.b ? static_cast<Function*>(as_obj(*--sp)) : f->fn)->fields) {
          *sp++ = ov(fields);
          *sp++ = f->thisv;
          CHECK(do_call(0, R_DISCARD, false, Value()));
          goto reload;
        }
        break;
      CASE(OP_SET_FIELDS) {
        Function* fields = static_cast<Function*>(as_obj(sp[-1]));
        fields->home = as_obj(sp[-2]);
        static_cast<Function*>(as_obj(sp[-3]))->fields = fields;
        sp--;
        break;
      }
      HOT_AS(OP_STATIC_FIELD, OP_STATIC_BLOCK)
      CASE(OP_STATIC_BLOCK) {
        // [constructor, prototype, (key,) function]: the function runs with the constructor as `this`
        bool field = in.op == OP_STATIC_FIELD;
        Value ctor = sp[field ? -4 : -3], v;
        static_cast<Function*>(as_obj(sp[-1]))->home = as_obj(ctor);
        CHECK(call(sp[-1], ctor, nullptr, 0, v));
        if (field) {
          if (in.a) {
            if (find_own(as_obj(ctor), sp[-2].p)) {
              throw_type("Cannot initialize a private static field twice");
              goto do_throw;
            }
            if (!as_obj(ctor)->extensible) {
              throw_type("Cannot define a private static field on a class that is not extensible");
              goto do_throw;
            }
            add_prop(as_obj(ctor), sp[-2].p, v, P_WRITABLE);
          } else {
            Key k;
            CHECK(to_key(sp[-2], k));
            CHECK(can_define(*this, as_obj(ctor), k));
            CHECK(define_own(as_obj(ctor), k, v, P_DATA));
          }
          sp--;
        }
        sp--;
        break;
      }
      CASE(OP_SET_HOME)
        static_cast<Function*>(as_obj(sp[-1]))->home = as_obj(sp[-2]);
        sp[-2] = sp[-1];
        sp--;
        break;
      CASE(OP_TO_PROPKEY) {
        Key k;
        CHECK(to_key(sp[-1], k));
        sp[-1] = key_value(k);
        break;
      }

      // ---- exceptions and iteration ----
      CASE(OP_TRY_PUSH) handlers.push_back(Handler{f, code->code.data() + in.a, sp, in.b != 0}); break;
      CASE(OP_TRY_POP) handlers.pop_back(); break;
      CASE(OP_FOR_IN_INIT) {
        IterObj* it = new_iter(IT_KEYS, IW_KEYS, Value());
        if (!sp[-1].is_nullish()) {
          Object* o;
          CHECK(to_object(sp[-1], o));
          it->target = ov(o);
          std::vector<Object*> chain;
          for (Object* q = o; q;) {
            std::size_t before = it->keys.size();
            CHECK(own_keys(q, it->keys, true, true, false));
            if (q != o) {  // an inherited name that an earlier object has, enumerable or not, is dropped
              std::size_t w = before;
              for (std::size_t i = before; i < it->keys.size(); i++) {
                bool dup = false;
                for (std::size_t j = 0; j < before && !dup; j++) dup = as_str(it->keys[j])->s == as_str(it->keys[i])->s;
                for (std::size_t j = 0; j < chain.size() && !dup; j++) {
                  Value cur;
                  if (!chain[j]->is_proxy) dup = get_own(chain[j], key_of(as_str(it->keys[i])), cur) != 0;
                }
                if (!dup) it->keys[w++] = it->keys[i];
              }
              it->keys.resize(w);
            }
            chain.push_back(q);
            CHECK(get_proto(q, q));
          }
        } else {
          it->target = ov(it);
        }
        sp[-1] = ov(it);
        break;
      }
      CASE(OP_FOR_IN_NEXT) {
        Value v;
        bool done;
        CHECK(iter_step(static_cast<IterObj*>(as_obj(sp[-1])), v, done));
        if (done) pc = code->code.data() + in.a;
        else *sp++ = v;
        break;
      }
      CASE(OP_FOR_OF_INIT) {
        Value v = sp[-1];
        if (in.b == 2) {  // V is an iterator already
          Value next;
          CHECK(get(v, a_next, next));
          IterObj* rec = new_iter(IT_USER, IW_VALUES, v);
          rec->keys.push_back(next);
          sp[-1] = ov(rec);
          break;
        }
        if (v.t == T_STR && plain_string_iteration()) {
          sp[-1] = ov(new_iter(IT_STRING, IW_VALUES, v));
          break;
        }
        if (v.t == T_OBJ) {
          Object* o = as_obj(v);
          if (plain_iteration(o)) {
            if (o->cls == C_MAP || o->cls == C_SET) sp[-1] = ov(new_iter(IT_MAP, o->cls == C_MAP ? IW_ENTRIES : IW_VALUES, v));
            else sp[-1] = ov(new_iter(IT_ARRAY, IW_VALUES, v));
            break;
          }
        }
        Value fn, it;
        if (v.is_nullish()) {
          throw_type("%s is not iterable", inspect(v, 1).c_str());
          goto do_throw;
        }
        CHECK(get(v, sym_iterator, fn));
        if (!is_callable(fn)) {
          throw_type("%s is not iterable", inspect(v, 1).c_str());
          goto do_throw;
        }
        CHECK(call(fn, v, nullptr, 0, it));
        if (it.t != T_OBJ) {
          throw_type("Result of the Symbol.iterator method is not an object");
          goto do_throw;
        }
        sp[-1] = it;
        if (in.b) {  // b: a loop, which reads `next` once
          Value next;
          CHECK(get(it, a_next, next));
          if (as_obj(it)->cls == C_ITER && native_next(as_obj(it)->proto, next)) break;
          IterObj* rec = new_iter(IT_USER, IW_VALUES, it);
          rec->keys.push_back(next);
          sp[-1] = ov(rec);
        }
        break;
      }
      CASE(OP_FOR_OF_NEXT) {
        IterObj* it = static_cast<IterObj*>(as_obj(sp[-1]));
        if (it->mode != IT_USER) {
          Value v;
          bool done;
          CHECK(iter_step(it, v, done));
          if (done) pc = code->code.data() + in.a;
          else *sp++ = v;
          break;
        }
        Value next = it->keys[0], target = it->target;
        if (as_obj(target)->cls == C_GENERATOR && !static_cast<GenObj*>(as_obj(target))->is_async && next.t == T_OBJ && as_obj(next)->cls == C_FUNCTION &&
            static_cast<Function*>(as_obj(next))->native == gen_resume && !static_cast<Function*>(as_obj(next))->data) {
          CHECK(resume_gen(static_cast<GenObj*>(as_obj(target)), 0, Value(), R_FOROF, in.a));
          goto reload;
        }
        *sp++ = next;
        *sp++ = target;
        CHECK(do_call(0, R_FOROF, false, Value(), in.a));
        goto reload;
      }
      CASE(OP_AOT)
        if (aot_stress) {
          aot_stress = aot_stress * 1664525u + 1013904223u;
          if (aot_stress >> 30) {  // three entries in four
            f->pc = pc - 1;
            goto leave_aot;
          }
        }
        switch (code->aot->fn(*this, f, static_cast<int>(pc - 1 - code->code.data()))) {
          case A_RELOAD: goto reload;
          case A_THROW: goto do_throw;
          case A_RETURN: rv = aot_ret; goto do_return;
          default:
          leave_aot:  // one instruction that the lowered code leaves to the evaluator, which goes on to the next entry
            f = fp;  // a function that the lowered code called may be on top now
            base = f->base;
            code = f->code;
            pc = f->pc;
            left = *pc;
            left.op = code->aot->ops[pc - code->code.data()];
            ip = &left;
            f->pc = ++pc;
            lsp = sp;
            goto dispatch;
        }
      default:
        throw_error("Error", "internal: bad opcode %d", in.op);
        goto do_throw;
    }
    continue;

  do_throw:
    if (exc.is_uninit()) {
      // A generator's return(): only the finally blocks of its own frame see it; then the frame returns the value.
      while (!handlers.empty() && handlers.back().frame == fp) {
        Handler h = handlers.back();
        handlers.pop_back();
        if (!h.finally) continue;
        sp = h.sp;
        *sp++ = exc;
        has_exc = false;
        fp->pc = h.pc;
        goto reload;
      }
      has_exc = false;
      exc = Value();
      f = fp;
      rv = f->gen->ret;
      goto do_return;
    }
    while (!handlers.empty() && handlers.back().frame >= entry) {
      Handler h = handlers.back();
      handlers.pop_back();
      if (h.frame > fp) continue;
      for (Frame* q = fp; q > h.frame; q--)
        if (q->gen) q->gen->state = G_DONE;
      fp = h.frame;
      sp = h.sp;
      *sp++ = exc;
      has_exc = false;
      fp->pc = h.pc;
      goto reload;
    }
    for (Frame* q = fp; q >= entry; q--)
      if (q->gen) q->gen->state = G_DONE;
    sp = entry->base - 2;
    fp = entry - 1;
    run_depth--;
    return false;
  }
}
#undef in

#undef CHECK

// ---- running, from the host ----

State::State() : I(new StateImpl(*this)) {
  out = [](std::string_view s) { fwrite(s.data(), 1, s.size(), stdout); };
  err = [](std::string_view s) { fwrite(s.data(), 1, s.size(), stderr); };
  I->init_lib();
}

State::~State() {
  I->free_modules();
  I->atoms.clear();
  while (I->nobjs) {
    GcObj* o = I->heap[--I->nobjs];
    if (o->gk == G_STR) static_cast<Str*>(o)->atom = false;
    I->free_obj(o);
  }
  I->regex_cache_clear();
  delete[] I->stack;
  delete[] I->frames;
  delete I;
  cells_trim();
}

int State::create_realm() { return I->new_realm(); }

int State::enter_realm(int realm) {
  int was = I->realm;
  I->enter_realm(realm);
  return was;
}

Result State::exec(std::string_view src, std::string_view filename) {
  I->ensure_stack();
  StateImpl::CEntry entry(*I);
  I->has_exc = false;
  FuncProto* p = I->compile(src, filename);
  if (!p) {
    Result bad = I->error_result();
    bad.parse_error = true;
    return bad;
  }
  Function* fn = I->new_closure(p);
  Result r;
  if (!I->call(ov(fn), ov(I->global), nullptr, 0, r.value)) return I->error_result();
  if (jobs_on_return && !I->run_depth && I->job_head < I->jobs.size()) {
    int pin = this->pin(r.value);
    I->run_jobs();
    r.value = pinned(pin);
    unpin(pin);
  }
  return r;
}

Result State::call(Value fn, Value this_val, const std::vector<Value>& args) {
  I->has_exc = false;
  Result r;
  if (!I->call(fn, this_val, args.data(), static_cast<int>(args.size()), r.value)) return I->error_result();
  if (jobs_on_return && !I->run_depth && I->job_head < I->jobs.size()) {
    int pin = this->pin(r.value);
    I->run_jobs();
    r.value = pinned(pin);
    unpin(pin);
  }
  return r;
}

void State::run_jobs() {
  if (!I->run_depth) I->run_jobs();
}

Result State::construct(Value fn, const std::vector<Value>& args) {
  I->has_exc = false;
  Result r;
  if (!I->construct(fn, args.data(), static_cast<int>(args.size()), r.value)) return I->error_result();
  return r;
}

}  // namespace js
}  // namespace nfcast
