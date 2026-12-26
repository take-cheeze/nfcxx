// nfcast-js: the heap and its collector, strings, properties, conversions, the value API (docs/notes/nfcast-js.md).
#include <charconv>
#include <algorithm>

#include "nfcast_js_impl.hpp"

namespace nfcast {
namespace js {

// ---- UTF-8 / UTF-16 ----

std::u16string_view int_digits(double d, char16_t (&digits)[24]) {
  if (!(d > -1e15 && d < 1e15) || d != std::floor(d)) return {};
  std::uint64_t u = static_cast<std::uint64_t>(std::fabs(d));
  int at = 24;
  do {
    digits[--at] = static_cast<char16_t>(u'0' + u % 10);
    u /= 10;
  } while (u);
  if (d < 0) digits[--at] = u'-';
  return {digits + at, static_cast<std::size_t>(24 - at)};
}

bool append_int(std::u16string& out, double d) {
  char16_t buf[24];
  const std::u16string_view digits = int_digits(d, buf);
  out += digits;
  return !digits.empty();
}

std::u16string utf8_to_utf16(std::string_view s) {
  std::u16string r;
  std::size_t i = 0, n = s.size();
  for (std::uint64_t w; i + 8 <= n; i += 8) {
    std::memcpy(&w, s.data() + i, 8);
    if (w & 0x8080808080808080u) break;
  }
  while (i < n && static_cast<unsigned char>(s[i]) < 0x80) i++;
  r.resize(i);  // the ASCII part widens in one go
  for (std::size_t k = 0; k < i; k++) r[k] = static_cast<unsigned char>(s[k]);
  if (i == n) return r;
  r.reserve(n);
  while (i < n) {
    unsigned char c = s[i];
    std::uint32_t cp;
    int len;
    if (c < 0x80) cp = c, len = 1;
    else if ((c & 0xe0) == 0xc0) cp = c & 0x1f, len = 2;
    else if ((c & 0xf0) == 0xe0) cp = c & 0x0f, len = 3;
    else if ((c & 0xf8) == 0xf0) cp = c & 0x07, len = 4;
    else cp = 0xfffd, len = 1;
    if (i + len > n) cp = 0xfffd, len = 1;
    for (int k = 1; k < len; k++) {
      unsigned char d = s[i + k];
      if ((d & 0xc0) != 0x80) {
        cp = 0xfffd;
        len = k;
        break;
      }
      cp = (cp << 6) | (d & 0x3f);
    }
    i += len;
    if (cp >= 0x10000) {
      cp -= 0x10000;
      r.push_back(static_cast<char16_t>(0xd800 + (cp >> 10)));
      r.push_back(static_cast<char16_t>(0xdc00 + (cp & 0x3ff)));
    } else {
      r.push_back(static_cast<char16_t>(cp));
    }
  }
  return r;
}

std::string utf16_to_utf8(std::u16string_view s) {
  std::string r;
  r.reserve(s.size());
  for (std::size_t i = 0; i < s.size(); i++) {
    std::uint32_t cp = s[i];
    if (cp >= 0xd800 && cp < 0xdc00 && i + 1 < s.size() && s[i + 1] >= 0xdc00 && s[i + 1] < 0xe000) {
      cp = 0x10000 + ((cp - 0xd800) << 10) + (s[i + 1] - 0xdc00);
      i++;
    }
    if (cp < 0x80) {
      r.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
      r.push_back(static_cast<char>(0xc0 | (cp >> 6)));
      r.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
    } else if (cp < 0x10000) {
      r.push_back(static_cast<char>(0xe0 | (cp >> 12)));
      r.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
      r.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
    } else {
      r.push_back(static_cast<char>(0xf0 | (cp >> 18)));
      r.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3f)));
      r.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
      r.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
    }
  }
  return r;
}

// ---- allocation ----

NFCAST_JS_THREAD_LOCAL FreeCell* free_cells[kCellMax / kCellStep + 1];

void cells_trim() {
  for (FreeCell*& head : free_cells)
    while (FreeCell* c = head) {
      head = c->next;
      ::operator delete(c);
    }
}

namespace {
// A thread that ends gives back what its lists hold, though the State it used may live on.
struct CellsOfThread {
  bool used = false;
  ~CellsOfThread() { cells_trim(); }
};
}  // namespace

static void cells_owned() {
  static NFCAST_JS_THREAD_LOCAL CellsOfThread owner;
  owner.used = true;
}

void* cell_new(std::size_t n) {
#if !defined(NFCAST_JS_NO_CELLS)
  cells_owned();
  if (n <= kCellMax) n = (n + kCellStep - 1) / kCellStep * kCellStep;
#endif
  return ::operator new(n);
}

void PropList::grow(std::size_t want) {
  Prop* q = static_cast<Prop*>(cell_alloc(want * sizeof(Prop)));
  for (std::uint32_t i = 0; i < n; i++) ::new (q + i) Prop(p[i]);
  drop();
  p = q;
  cap = static_cast<std::uint32_t>(want);
  inside = 0;
}

void StateImpl::heap_full() {
  if (nobjs >= gc_threshold) gc_pending = true;
  if (nobjs == heap.size()) heap.resize(std::max<std::size_t>(4096, nobjs * 2));
  heap_check = nobjs < gc_threshold ? std::min(gc_threshold, heap.size()) : heap.size();
}

// ROPE: the halves are copied into place from the end, with a stack of our own: a string appended to in a loop is a
// chain as deep as the loop was long.
void StrText::join() const {
  std::u16string out(n, u'\0');
  std::size_t pos = n;
  std::vector<const Str*> todo{left, right};
  while (!todo.empty()) {
    const Str* s = todo.back();
    todo.pop_back();
    if (s->s.left) {
      todo.push_back(s->s.left);
      todo.push_back(s->s.right);
    } else {
      pos -= s->s.n;
      std::memcpy(&out[pos], s->s.p, s->s.n * sizeof(char16_t));
    }
  }
  hold(std::move(out));
  left = right = nullptr;
}

// The name of a function defined under K: the key, a symbol's description in brackets, PREFIX ("get ") before it.
Str* StateImpl::key_name(const Key& k, const char* prefix) {
  std::u16string out;
  if (prefix) out = utf8_to_utf16(prefix);
  if (k.is_index) {
    out += num_to_str(k.index)->s.get();
  } else if (k.atom->gk == G_SYM) {
    Symbol* y = static_cast<Symbol*>(k.atom);
    if (y->desc) out += u"[" + y->desc->s.str() + u"]";
  } else {
    out += static_cast<Str*>(k.atom)->s.get();
  }
  return new_str(out);
}

Str* StateImpl::new_rope(Str* a, Str* b) {
  Str* r = new Str;
  r->s.left = a;
  r->s.right = b;
  r->s.n = a->s.size() + b->s.size();
  link(r, G_STR);
  return r;
}

Str* StateImpl::new_str(std::u16string_view s) { return new_str(s, std::u16string_view()); }

Str* StateImpl::new_str(std::u16string_view a, std::u16string_view b) {
  const std::size_t n = a.size() + b.size();
  Str* r = ::new (cell_alloc(Str::cell_size(n))) Str;
  char16_t* t = reinterpret_cast<char16_t*>(r + 1);
  std::copy(a.begin(), a.end(), t);
  std::copy(b.begin(), b.end(), t + a.size());
  t[n] = 0;
  r->s.p = t;
  r->s.n = n;
  r->inl = true;
  link(r, G_STR);
  str_bytes += n * sizeof(char16_t);
  if (str_bytes > (64u << 20)) gc_pending = true;
  return r;
}

Str* StateImpl::new_str(std::u16string&& s) {
  if (Str::cell_size(s.size()) <= kCellMax) return new_str(std::u16string_view(s));
  Str* r = new Str;
  r->s.hold(std::move(s));
  link(r, G_STR);
  str_bytes += r->s.size() * sizeof(char16_t);
  if (str_bytes > (64u << 20)) gc_pending = true;
  return r;
}

Str* StateImpl::char_str(char16_t c) {
  if (c >= sizeof char_atoms / sizeof *char_atoms) return new_str(std::u16string_view(&c, 1));
  if (!char_atoms[c]) {
    char_atoms[c] = intern(std::u16string_view(&c, 1));
    perm.push_back(char_atoms[c]);
  }
  return char_atoms[c];
}

Str* StateImpl::new_str_utf8(std::string_view s) { return new_str(utf8_to_utf16(s)); }

Str* StateImpl::intern(std::u16string_view s) {
  auto it = atoms.find(s);
  if (it != atoms.end()) return it->second;
  Str* r = new_str(s);
  r->atom = true;
  atoms.emplace(std::u16string_view(r->s), r);
  return r;
}

Str* StateImpl::intern_ascii(const char* s) {
  std::u16string w;
  for (; *s; s++) w.push_back(static_cast<unsigned char>(*s));
  return intern(w);
}

Str* StateImpl::to_atom(Str* s) { return s->atom ? s : intern(s->s); }

Symbol* StateImpl::new_symbol(Str* desc) {
  Symbol* r = new Symbol;
  r->desc = desc;
  link(r, G_SYM);
  return r;
}

Object* StateImpl::new_object(Object* proto, int room) {
  if (room > kMaxRoom) room = kMaxRoom;
  Object* o = ::new (cell_alloc(sizeof(Object) + static_cast<std::size_t>(room) * sizeof(Prop))) Object;
  if (room) {
    o->room = static_cast<std::uint8_t>(room);
    o->props.p = reinterpret_cast<Prop*>(o + 1);
    o->props.cap = static_cast<std::uint32_t>(room);
    o->props.inside = 1;
  }
  o->proto = proto;
  o->shape = 1;
  link(o, G_OBJ);
  return o;
}

Array* StateImpl::new_array(std::size_t n) {
  Array* a = new Array;
  a->cls = C_ARRAY;
  a->proto = array_proto;
  a->shape = 1;
  a->elems.resize(n);
  link(a, G_OBJ);
  return a;
}

Function* StateImpl::new_function(std::uint8_t kind) {
  Function* f = new Function;
  f->cls = C_FUNCTION;
  f->fkind = kind;
  f->proto = function_proto;
  f->realm = static_cast<std::uint16_t>(realm);
  link(f, G_OBJ);
  return f;
}

Function* StateImpl::new_native(const char* name, NativeFn fn, int length, void* data) {
  Function* f = new_function(F_NATIVE);
  f->native = fn;
  f->data = data;
  f->length = length;
  f->name = intern(utf8_to_utf16(name));
  f->ctor = false;
  return f;
}

Function* StateImpl::new_closure(FuncProto* p) {
  Function* f = new_function(p->fkind);
  f->code = p;
  f->length = p->length;
  f->name = p->name;
  if (p->is_generator) f->proto = p->is_async ? async_generator_function_proto : generator_function_proto;
  else if (p->is_async) f->proto = async_function_proto;
  return f;
}

Wrapper* StateImpl::new_wrapper(Class c, Object* proto, Value prim) {
  Wrapper* w = new Wrapper;
  w->cls = c;
  w->proto = proto;
  w->prim = prim;
  link(w, G_OBJ);
  return w;
}

Object* StateImpl::iter_proto_of(IterObj* it) {
  if (it->mode == IT_MAP) return as_obj(it->target)->cls == C_SET ? set_iter_proto : map_iter_proto;
  return it->mode == IT_STRING ? string_iter_proto : iter_proto;
}

bool StateImpl::native_next(Object* proto, Value fn) {
  return fn.t == T_OBJ && as_obj(fn)->cls == C_FUNCTION && static_cast<Function*>(as_obj(fn))->fkind == F_NATIVE && static_cast<Function*>(as_obj(fn))->data == proto;
}

bool StateImpl::plain_string_iteration() {
  Prop* p = find_own(string_proto, sym_iterator);
  return p && p->v.p == string_values.p && native_next(string_iter_proto, get_data(string_iter_proto, a_next));
}

bool StateImpl::plain_iteration(Object* o) {
  Object *home = nullptr, *steps = nullptr;
  if (o->cls == C_ARRAY) home = array_proto, steps = iter_proto;
  else if (o->cls == C_ARGUMENTS) home = o, steps = iter_proto;
  else if (o->cls == C_MAP) home = map_proto, steps = map_iter_proto;
  else if (o->cls == C_SET) home = set_proto, steps = set_iter_proto;
  if (!home || (home != o && (o->proto != home || (!o->props.empty() && find_own(o, sym_iterator))))) return false;
  if (!native_next(steps, get_data(steps, a_next))) return false;
  Prop* p = find_own(home, sym_iterator);
  if (!p || (p->flags & P_ACCESSOR) || p->v.t != T_OBJ) return false;
  Value walk = p->v;
  bool own = o->cls == C_MAP || o->cls == C_SET ? as_obj(walk)->cls == C_FUNCTION && static_cast<Function*>(as_obj(walk))->fkind == F_NATIVE : walk.p == array_values.p;
  return own;
}

IterObj* StateImpl::new_iter(IterMode m, IterWhat w, Value target) {
  IterObj* it = new IterObj;
  it->cls = C_ITER;
  it->mode = m;
  it->what = w;
  it->target = target;
  it->proto = iter_proto_of(it);
  link(it, G_OBJ);
  return it;
}

void StateImpl::constructed(Frame* f) {
  if (f->thisv.t != T_OBJ || f->new_target.t != T_OBJ || as_obj(f->new_target)->cls != C_FUNCTION) return;
  if (FuncProto* p = static_cast<Function*>(as_obj(f->new_target))->code)
    p->made = static_cast<std::uint8_t>(std::min<std::size_t>(as_obj(f->thisv)->props.size(), kMaxRoom));
}

void StateImpl::materialize(Function* f) {
  f->materialized = true;
  Intrinsics& own = realms.empty() ? *this : intrinsics(f->realm);
  add_prop(f, a_length, Value::number(f->length), P_CONFIG);
  add_prop(f, a_name, sv(f->name ? f->name : a_empty), P_CONFIG);
  // A sloppy function's own caller and arguments (null: nothing is tracked) keep Function.prototype's THROWER
  // accessors from answering for it, as code written before strict mode expects.
  if (f->fkind == F_NORMAL && f->code && !f->code->strict && !f->code->is_generator && !f->code->is_async) {
    add_prop(f, a_arguments, Value::null(), 0);
    add_prop(f, a_caller, Value::null(), 0);
  }
  if (f->code && f->code->is_generator) {
    add_prop(f, a_prototype, ov(new_object(f->code->is_async ? own.async_generator_proto : own.generator_proto)), P_WRITABLE);  // what its generators inherit from
  } else if (f->fkind == F_NORMAL && !(f->code && f->code->is_async)) {
    Object* proto = new_object(own.object_proto);
    add_prop(proto, a_constructor, ov(f), P_WRITABLE | P_CONFIG);
    add_prop(f, a_prototype, ov(proto), P_WRITABLE);
  }
}

// ---- collector ----

void StateImpl::mark_obj(GcObj* o) {
  if (!o || o->marked) return;
  o->marked = 1;
  if (o->gk != G_STR || static_cast<Str*>(o)->s.left) mark_stack.push_back(o);  // a string has children only as a ROPE
}

void StateImpl::mark_value(Value v) {
  if (v.t >= T_STR) mark_obj(v.p);
}

void State::mark(Value v) { I->mark_value(v); }

void StateImpl::free_obj(GcObj* o) {
  switch (o->gk) {
    case G_STR: {
      Str* s = static_cast<Str*>(o);
      if (s->atom) atoms.erase(std::u16string_view(s->s));
      const std::size_t bytes = s->inl ? Str::cell_size(s->s.n) : sizeof(Str);
      s->~Str();
      cell_free(s, bytes);
      break;
    }
    case G_SYM: delete static_cast<Symbol*>(o); break;
    case G_CELL: delete static_cast<Cell*>(o); break;
    case G_ACC: delete static_cast<Accessor*>(o); break;
    case G_BIGINT: delete static_cast<BigIntObj*>(o); break;
    case G_CODE:
      for (auto& e : static_cast<FuncProto*>(o)->regexes) regex_free(e.second);
      delete static_cast<FuncProto*>(o);
      break;
    default: {
      Object* b = static_cast<Object*>(o);
      delete b->index;
      switch (b->cls) {
        case C_ARRAY:
        case C_ARGUMENTS:
          if (static_cast<Array*>(b)->mapped) delete static_cast<MapArgs*>(b);
          else delete static_cast<Array*>(b);
          break;
        case C_PROXY:
        case C_FUNCTION: delete static_cast<Function*>(b); break;
        case C_BOOLEAN:
        case C_NUMBER:
        case C_STRING:
        case C_SYMBOL:
        case C_BIGINT:
        case C_DATE: delete static_cast<Wrapper*>(b); break;
        case C_MAP:
        case C_SET: delete static_cast<MapObj*>(b); break;
        case C_ITER: delete static_cast<IterObj*>(b); break;
        case C_GENERATOR: delete static_cast<GenObj*>(b); break;
        case C_ARRAYBUFFER: delete static_cast<ArrayBufferObj*>(b); break;
        case C_TYPEDARRAY: delete static_cast<TypedArrayObj*>(b); break;
        case C_DATAVIEW: delete static_cast<DataViewObj*>(b); break;
        case C_REGEXP:
          regex_free(static_cast<RegexObj*>(b)->prog);
          delete static_cast<RegexObj*>(b);
          break;
        case C_HOST: {
          HostObj* h = static_cast<HostObj*>(b);
          if (h->hcls) h->hcls->finalize(h->data);
          delete h;
          break;
        }
        default: {
          std::size_t bytes = sizeof(Object) + b->room * sizeof(Prop);
          b->~Object();
          cell_free(b, bytes);
        }
      }
    }
  }
}

void StateImpl::collect() {
  gc_pending = S.gc_stress;
  for (GcObj* o : perm) mark_obj(o);
  auto mark_realm = [&](Intrinsics& r) {
    r.each_object([&](Object* o) { mark_obj(o); });
    mark_obj(r.rx_last);
    mark_obj(r.rx_input);
    mark_obj(r.eval_fn);
    mark_obj(r.proxy_fn);
    mark_obj(r.thrower);
    mark_obj(r.thrower_acc);
    mark_value(r.array_values);
    mark_value(r.string_values);
    for (auto& w : r.rx_orig) mark_obj(w.fn);
  };
  mark_realm(*this);
  for (std::size_t i = 0; i < realms.size(); i++)
    if (static_cast<int>(i) != realm) mark_realm(*realms[i]);
  for (auto& e : sym_registry) {
    mark_obj(e.first);
    mark_obj(e.second);
  }
  for (Value* p = stack; p && p < sp; p++) mark_value(*p);
  for (Frame* f = frames ? frames + 1 : nullptr; f && f <= fp; f++) {
    mark_obj(f->fn);
    mark_obj(f->code);
    mark_value(f->thisv);
    mark_value(f->new_target);
    mark_obj(f->gen);
  }
  if (has_exc) mark_value(exc);
  for (auto& e : scripts) mark_obj(e.second);
  for (Value& v : pins) mark_value(v);
  for (Value& v : jobs) mark_value(v);
  for (Waiter& w : waiters) mark_value(w.buffer), mark_value(w.resolve);
  mark_modules();
  while (!mark_stack.empty()) {
    GcObj* o = mark_stack.back();
    mark_stack.pop_back();
    switch (o->gk) {
      case G_SYM: mark_obj(static_cast<Symbol*>(o)->desc); break;
      case G_STR:
        mark_obj(static_cast<Str*>(o)->s.left);
        mark_obj(static_cast<Str*>(o)->s.right);
        break;
      case G_BIGINT: break;
      case G_CELL: mark_value(static_cast<Cell*>(o)->v); break;
      case G_ACC:
        mark_value(static_cast<Accessor*>(o)->get);
        mark_value(static_cast<Accessor*>(o)->set);
        break;
      case G_CODE: {
        FuncProto* p = static_cast<FuncProto*>(o);
        for (Value& v : p->consts) mark_value(v);
        for (FuncProto* q : p->protos) mark_obj(q);
        for (auto& site : p->eval_sites)
          for (auto& e : site.cache) mark_obj(e.second);
        mark_obj(p->name);
        if (p->label) mark_obj(p->label);
        break;
      }
      case G_OBJ: {
        Object* b = static_cast<Object*>(o);
        mark_obj(b->proto);
        for (Prop& p : b->props) {
          mark_obj(p.key);
          mark_value(p.v);
        }
        switch (b->cls) {
          case C_ARRAY:
          case C_ARGUMENTS:
            for (Value& v : static_cast<Array*>(b)->elems) mark_value(v);
            if (static_cast<Array*>(b)->mapped)
              for (Cell* c : static_cast<MapArgs*>(b)->map)
                if (c) mark_obj(c);
            break;
          case C_PROXY:
          case C_FUNCTION: {
            Function* f = static_cast<Function*>(b);
            mark_obj(f->code);
            for (Cell* c : f->upvals) mark_obj(c);
            mark_value(f->bound_this);
            mark_obj(f->home);
            mark_obj(f->target);
            mark_obj(f->fields);
            mark_obj(f->name);
            for (Value& v : f->bound_args) mark_value(v);
            break;
          }
          case C_BOOLEAN:
          case C_NUMBER:
          case C_STRING:
          case C_SYMBOL:
          case C_BIGINT:
          case C_DATE: mark_value(static_cast<Wrapper*>(b)->prim); break;
          case C_MAP:
          case C_SET:
            for (auto& e : static_cast<MapObj*>(b)->entries) {
              mark_value(e.k);
              mark_value(e.v);
            }
            break;
          case C_ITER: {
            IterObj* it = static_cast<IterObj*>(b);
            mark_value(it->target);
            for (Value& v : it->keys) mark_value(v);
            break;
          }
          case C_TYPEDARRAY: mark_obj(static_cast<TypedArrayObj*>(b)->buf); break;
          case C_DATAVIEW: mark_obj(static_cast<DataViewObj*>(b)->buf); break;
          case C_REGEXP:
            mark_obj(static_cast<RegexObj*>(b)->source);
            mark_obj(static_cast<RegexObj*>(b)->flags);
            break;
          case C_GENERATOR: {
            GenObj* g = static_cast<GenObj*>(b);
            mark_obj(g->fn);
            for (Value& v : g->stack) mark_value(v);
            mark_value(g->thisv);
            mark_value(g->new_target);
            mark_value(g->ret);
            mark_value(g->resolve);
            mark_value(g->reject);
            for (auto& r : g->queue) {
              mark_value(r.v);
              mark_value(r.resolve);
              mark_value(r.reject);
            }
            break;
          }
          case C_HOST: {
            HostObj* h = static_cast<HostObj*>(b);
            if (h->hcls) h->hcls->trace(S, h->data);
            break;
          }
          default: break;
        }
        break;
      }
      default: break;
    }
  }
  cells_owned();
  cells_trim();
  std::size_t live = 0;
  GcObj** const objs = heap.data();
  for (std::size_t i = 0; i < nobjs; i++) {
#if defined(__GNUC__) || defined(__clang__)
    if (i + 16 < nobjs) __builtin_prefetch(objs[i + 16], 1);
#endif
    GcObj* o = objs[i];
    if (o->marked) {
      o->marked = 0;
      objs[live++] = o;
    } else {
      Object* plain = o->gk == G_OBJ ? static_cast<Object*>(o) : nullptr;
      if (plain && plain->cls == C_OBJECT && !plain->index) {
        plain->props.drop();
        cell_free(plain, sizeof(Object) + plain->room * sizeof(Prop));
      } else {
        free_obj(o);
      }
    }
  }
  look_gen++;  // an address in it may be another object's next
  S.stats.collections++;
  S.stats.frees += nobjs - live;
  nobjs = live;
  str_bytes = 0;
  gc_threshold = std::max<std::size_t>(20000, live * 2);
  if (heap.size() / 4 > gc_threshold) {
    heap.resize(gc_threshold);
    heap.shrink_to_fit();
  }
  heap_check = std::min(gc_threshold, heap.size());
  S.stats.live = live;
}

// ---- own properties ----

static void build_index(Object* o) {
  o->index = new PropIndex;
  o->index->build(o->props);
}

Prop* StateImpl::find_own(Object* o, GcObj* key) {
  if (o->cls == C_FUNCTION && !static_cast<Function*>(o)->materialized) materialize(static_cast<Function*>(o));
  if (o->props.size() > 8) {
    if (!o->index) build_index(o);
    return o->index->find(o->props, key);
  }
  for (Prop& p : o->props)
    if (p.key == key) return &p;
  return nullptr;
}

static inline bool starts_like_number(GcObj* key) {
  if (key->gk != G_STR) return false;
  std::u16string_view s = static_cast<Str*>(key)->s;
  return !s.empty() && ((s[0] >= u'0' && s[0] <= u'9') || s[0] == u'-' || s[0] == u'I' || s[0] == u'N');
}

bool StateImpl::ta_no_element(Object* o, const Key& k) {
  if (o->cls != C_TYPEDARRAY || k.is_index || !starts_like_number(k.atom)) return false;
  Str* s = static_cast<Str*>(k.atom);
  if (s->s == u"-0") return true;
  Str* back;
  return to_str(Value::number(str_to_num(s->s)), back) && back->s == s->s;
}

// Whether looking for NAME in O's `props` does not answer for O: a proxy, and a function whose name, prototype, caller and
// arguments are made when first asked for (materialize; nothing else is missing from its list).
inline bool StateImpl::not_plain(Object* o, Str* name) {
  return o->is_proxy || (o->cls == C_FUNCTION && !static_cast<Function*>(o)->materialized &&
                         (name == a_name || name == a_prototype || name == a_caller || name == a_arguments));
}
// NAME in O's `props`, making nothing.
static Prop* find_plain(Object* o, GcObj* key) {
  if (o->props.size() > 8) {
    if (!o->index) build_index(o);
    return o->index->find(o->props, key);
  }
  for (Prop& p : o->props)
    if (p.key == key) return &p;
  return nullptr;
}

// FAST_GET. The two below answer only what needs no more than a look at the properties: everything else (an accessor, a
// proxy, a string's `length`, a function's property not made yet, a property to add) is left to get_prop / put_prop,
// which decide the same way.
bool StateImpl::get_named(Object* o, Str* name, Ins* site, Value& out) {
  // site->b: one more than where the receiver kept the property the last time this instruction ran, 0: not known, below 0:
  // see look.
  std::size_t at = static_cast<std::uint32_t>(site->b) - 1u;
  if (at < o->props.size() && o->props[at].key == name && !(o->props[at].flags & P_ACCESSOR) && !o->is_proxy) {
    out.t = o->props[at].v.t;  // in two parts: see copy_to (nfcast_js_vm.cpp)
    std::memcpy(&out.n, &o->props[at].v.n, sizeof out.n);
    return true;
  }
  if (name == a_length) {
    if (o->cls == C_TYPEDARRAY && o->props.empty() && !o->is_proxy) {  // %TypedArray%.prototype's getter, unless the program put another in the way
      const Look* e = look(0, nullptr, o->proto, name);
      if (!e || e->at < 0) return false;
      const Prop& p = e->holder->props[static_cast<std::size_t>(e->at)];
      if (!(p.flags & P_ACCESSOR) || !is_ta_length(static_cast<Accessor*>(p.v.p)->get)) return false;
      out = Value::number(static_cast<double>(ta_length(o)));
      return true;
    }
    if (o->cls != C_ARRAY || o->is_proxy) return false;
    out = Value::number(static_cast<double>(static_cast<Array*>(o)->elems.size()));
    return true;
  }
  if (o->shape) {
    if (const Look* e = look(site, o->shape, o, o->proto, name)) {
      out = Value();
      if (e->at < 0) return true;
      Prop& p = (e->holder ? e->holder : o)->props[static_cast<std::size_t>(e->at)];
      if (!e->holder) site->b = e->at + 1;
      if (p.flags & P_ACCESSOR) return false;
      out = p.v;
      return true;
    }
  }
  for (Object* q = o; q; q = q->proto) {
    if (not_plain(q, name) || (q->cls == C_TYPEDARRAY && starts_like_number(name))) return false;
    if (Prop* found = q->props.empty() ? nullptr : find_plain(q, name)) {
      if (found->flags & P_ACCESSOR) return false;
      if (q == o) site->b = static_cast<std::int32_t>(found - o->props.data()) + 1;
      out = found->v;
      return true;
    }
    if (q != o) continue;
    if (const Look* e = look(site, 0, nullptr, o->proto, name)) {
      out = Value();
      if (e->at < 0) return true;
      Prop& p = e->holder->props[static_cast<std::size_t>(e->at)];
      if (p.flags & P_ACCESSOR) return false;
      out = p.v;
      return true;
    }
  }
  out = Value();
  return true;
}

// A method of a primitive (a string's, mostly): it has no properties of its own but a string's length and characters.
bool StateImpl::get_named_prim(Value b, Str* name, Value& out) {
  if (b.is_nullish()) return false;
  const Look* e = look(0, nullptr, proto_of(b), name);
  if (!e || e->at < 0) return false;
  Prop& p = e->holder->props[static_cast<std::size_t>(e->at)];
  if (p.flags & P_ACCESSOR) return false;
  out = p.v;
  return true;
}

std::uint32_t StateImpl::shape_step(std::size_t i, std::uint32_t from, GcObj* key) {
  for (std::size_t k = 1; k < 4; k++)
    if (shape_steps[i ^ k].from == from && shape_steps[i ^ k].key == key) {
      std::swap(shape_steps[i], shape_steps[i ^ k]);
      return shape_steps[i].to;
    }
  if (last_shape == 0xffffffffu) return 0;
  if (++shape_fills > 2 * shape_steps.size() && shape_steps.size() < kMaxSteps) {
    std::vector<ShapeStep> old(shape_steps.size() * 2);
    old.swap(shape_steps);
    shape_mask = shape_steps.size() - 1;
    shape_fills = 0;
    for (const ShapeStep& s : old) {
      if (!s.from) continue;
      std::size_t j = mix(s.from, s.key, nullptr) & shape_mask;
      for (std::size_t k = 0; k < 4; k++)
        if (!shape_steps[j ^ k].from) {
          shape_steps[j ^ k] = s;
          break;
        }
    }
    i = mix(from, key, nullptr) & shape_mask;
  }
  std::size_t at = i ^ (shape_fills & 3);
  for (std::size_t k = 4; k-- > 0;)
    if (!shape_steps[i ^ k].from) at = i ^ k;
  ShapeStep& s = shape_steps[at];
  s.from = from;
  s.key = key;
  return s.to = ++last_shape;
}

const StateImpl::Look* StateImpl::look_fill(std::size_t i, std::uint32_t shape, Object* o, Object* proto, Str* name) {
  for (std::size_t k = 2; k < 4; k++)
    if (looks[i ^ k].is(shape, proto, name, look_gen)) {
      std::swap(looks[i], looks[i ^ k]);
      return &looks[i];
    }
  if ((name == a_length && shape) || starts_like_number(name)) return nullptr;
  Object* holder = nullptr;
  Prop* found = shape ? find_plain(o, name) : nullptr;
  std::int32_t at = found ? static_cast<std::int32_t>(found - o->props.data()) : -1;
  if (!found) {
    for (Object* q = proto; q && !found; q = q->proto) {
      if (not_plain(q, name) || (name == a_length && q->cls != C_OBJECT)) return nullptr;  // (an array's or a string's is not in props)
      if ((found = find_plain(q, name))) holder = q, at = static_cast<std::int32_t>(found - q->props.data());
    }
    for (Object* q = proto; q; q = q->proto) {
      q->in_chain = true;
      if (q == holder) break;
    }
  }
  if (fills_gen != look_gen) fills_gen = look_gen, look_fills = 0;
  if (++look_fills > 2 * looks.size() && looks.size() < kMaxLooks) {
    looks.assign(looks.size() * 2, Look());
    look_mask = looks.size() - 1;
    look_fills = 0;
    i = mix(shape, name, proto) & look_mask;
  }
  std::size_t to = i ^ (look_fills & 3);
  for (std::size_t k = 4; k-- > 0;)
    if (looks[i ^ k].gen != look_gen) to = i ^ k;
  Look* e = &looks[to];
  e->shape = shape;
  e->gen = look_gen;
  e->proto = proto;
  e->name = name;
  e->holder = holder;
  e->at = at;
  return e;
}

bool StateImpl::set_named(Object* o, Str* name, Ins* site, Value v) {
  std::size_t at = static_cast<std::uint32_t>(site->b) - 1u;
  Prop* p;
  if (at < o->props.size() && o->props[at].key == name) {
    p = &o->props[at];
  } else {
    if (name == a_length || (o->cls == C_TYPEDARRAY && starts_like_number(name))) return false;
    if (o->shape && o->cls == C_OBJECT) {
      const Look* e = look(site, o->shape, o, o->proto, name);
      if (!e) return false;
      if (e->at < 0 || e->holder) {  // a new property, unless the object takes none or an inherited one decides
        if (!o->extensible || o == object_proto || (e->holder && (e->holder->props[static_cast<std::size_t>(e->at)].flags & (P_ACCESSOR | P_WRITABLE)) != P_WRITABLE)) return false;
        add_prop(o, name, v, P_DATA);
        return true;
      }
      p = &o->props[static_cast<std::size_t>(e->at)];
    } else {
      p = find_own(o, name);
      if (!p) return false;
    }
    site->b = static_cast<std::int32_t>(p - o->props.data()) + 1;
  }
  if ((p->flags & (P_ACCESSOR | P_WRITABLE)) != P_WRITABLE || o->is_proxy) return false;
  p->v = v;
  return true;
}

bool StateImpl::add_named(Object* o, Str* name, Value v) {
  if (o->cls != C_OBJECT || !o->extensible) return false;
  if (o->is_proxy || find_own(o, name)) return false;
  if (o->proto) {
    const Look* e = look(0, nullptr, o->proto, name);
    if (!e || e->at >= 0) return false;
  }
  add_prop(o, name, v, P_DATA);
  return true;
}

bool StateImpl::plain_protos() {
  Array* ap = static_cast<Array*>(array_proto);
  if (!ap->elems.empty() || ap->sparse || ap->proto != object_proto || object_proto->proto) return false;
  if (objproto_seen != objproto_gen) {
    objproto_seen = objproto_gen;
    objproto_indexed = false;
    for (Prop& p : object_proto->props)
      if (p.key->gk == G_STR && key_of(static_cast<Str*>(p.key)).is_index) objproto_indexed = true;
  }
  return !objproto_indexed;
}

Prop* StateImpl::add_prop(Object* o, GcObj* key, Value v, std::uint8_t flags) {
  if (o == object_proto) objproto_gen++;
  chain_changed(o);
  if (o->shape) o->shape = o->props.size() < kShapeProps ? shape_with(o->shape, key) : 0;
  o->props.push_back(Prop{key, flags, v});
  if (o->index) {
    if (o->props.size() * 2 > o->index->slots.size()) o->index->build(o->props);
    else o->index->put(key, static_cast<std::uint32_t>(o->props.size() - 1));
  }
  return &o->props.back();
}

void StateImpl::remove_prop(Object* o, GcObj* key) {
  for (std::size_t i = 0; i < o->props.size(); i++)
    if (o->props[i].key == key) {
      chain_changed(o);
      o->shape = 0;
      o->props.erase(o->props.begin() + i);
      delete o->index;
      o->index = nullptr;
      return;
    }
}

void StateImpl::set_data(Object* o, Str* key, Value v, std::uint8_t flags) {
  Prop* p = find_own(o, key);
  if (p) {
    p->v = v;
    p->flags = flags;
  } else {
    add_prop(o, key, v, flags);
  }
}

void StateImpl::set_data(Object* o, const char* key, Value v, std::uint8_t flags) { set_data(o, intern_ascii(key), v, flags); }

void StateImpl::def_native(Object* o, const char* name, NativeFn fn, int length) {
  set_data(o, name, ov(new_native(name, fn, length)), P_WRITABLE | P_CONFIG);
}

void StateImpl::def_getter(Object* o, const char* name, NativeFn fn) {
  Accessor* a = new Accessor;
  link(a, G_ACC);
  a->get = ov(new_native(name, fn, 0));
  set_data(o, intern_ascii(name), mk(T_OBJ, a), P_ACCESSOR | P_CONFIG);
}

Value StateImpl::get_data(Object* o, Str* key) {
  Prop* p = find_own(o, key);
  return p && !(p->flags & P_ACCESSOR) ? p->v : Value();
}

// ---- keys ----

Key StateImpl::key_of(Str* s) {
  Key k;
  std::u16string_view w = s->s;
  if (!w.empty() && w.size() <= 10 && w[0] >= '0' && w[0] <= '9' && (w[0] != '0' || w.size() == 1)) {
    std::uint64_t n = 0;
    bool digits = true;
    for (char16_t c : w) {
      if (c < '0' || c > '9') {
        digits = false;
        break;
      }
      n = n * 10 + (c - '0');
    }
    if (digits && n < 4294967295ull) {
      k.is_index = true;
      k.index = static_cast<std::uint32_t>(n);
      return k;
    }
  }
  k.atom = to_atom(s);
  return k;
}

bool StateImpl::to_key(Value v, Key& k) {
  switch (v.t) {
    case T_NUM:
      k = Key();
      if (is_index_num(v.n, k.index)) k.is_index = true;
      else k.atom = to_atom(num_to_str(v.n));
      return true;
    case T_STR: k = key_of(as_str(v)); return true;
    case T_SYM:
      k = Key();
      k.atom = v.p;
      return true;
    case T_BIGINT: k = key_of(bigint_to_str(v, 10)); return true;
    case T_OBJ: {
      Value p;
      if (!to_primitive(v, 2, p)) return false;
      return to_key(p, k);
    }
    default: {
      Str* s;
      if (!to_str(v, s)) return false;
      k = Key();
      k.atom = to_atom(s);
      return true;
    }
  }
}

GcObj* StateImpl::atom_of(const Key& k) {
  if (!k.is_index) return k.atom;
  bool small = k.index < sizeof int_atoms / sizeof *int_atoms;
  if (small && int_atoms[k.index]) return int_atoms[k.index];
  char buf[16];
  snprintf(buf, sizeof buf, "%u", static_cast<unsigned>(k.index));
  Str* s = intern_ascii(buf);
  if (small) {
    int_atoms[k.index] = s;
    perm.push_back(s);
  }
  return s;
}

Value StateImpl::key_value(const Key& k) {
  GcObj* a = atom_of(k);
  return mk(a->gk == G_SYM ? T_SYM : T_STR, a);
}

// ---- property operations ----

void sync_args(Array* a) {
  MapArgs* m = static_cast<MapArgs*>(a);
  for (std::size_t i = 0; i < m->map.size(); i++) {
    if (!m->map[i]) continue;
    if (!m->elems[i].is_uninit()) {
      m->elems[i] = m->map[i]->v;
    } else {  // redefined with other attributes
      std::u16string name = utf8_to_utf16(std::to_string(i));
      for (Prop& p : m->props)
        if (p.key->gk == G_STR && static_cast<Str*>(p.key)->s == name) p.v = m->map[i]->v;
    }
  }
}
// Whether O has dense elements, which are then up to date.
static inline bool has_elems(Object* o) {
  if (o->cls == C_ARRAY) return true;
  if (o->cls != C_ARGUMENTS) return false;
  if (static_cast<Array*>(o)->mapped) sync_args(static_cast<Array*>(o));
  return true;
}
// Element K of an arguments object was given V: its parameter gets it too, for the last time if CUT.
static inline void write_through(Array* a, std::uint32_t i, const Value* v, bool cut) {
  if (!a->mapped) return;
  std::vector<Cell*>& map = static_cast<MapArgs*>(a)->map;
  if (i >= map.size() || !map[i]) return;
  if (v) map[i]->v = *v;
  if (cut) map[i] = nullptr;
}

int StateImpl::get_own(Object* o, const Key& k, Value& out, std::uint8_t* flags) {
  if (o->is_proxy) return px_get_own(o, k, out, flags);
  if (k.is_index) {
    if (has_elems(o)) {
      Array* a = static_cast<Array*>(o);
      if (k.index < a->elems.size() && !a->elems[k.index].is_uninit()) {
        out = a->elems[k.index];
        if (flags) *flags = a->frozen ? P_ENUM : a->sealed ? P_ENUM | P_WRITABLE : P_DATA;
        return 1;
      }
      if (!a->sparse) return 0;
    }
    if (o->cls == C_STRING) {
      Str* s = as_str(static_cast<Wrapper*>(o)->prim);
      if (k.index < s->s.size()) {
        out = sv(char_str(s->s[k.index]));
        if (flags) *flags = P_ENUM;
        return 1;
      }
    }
    if (o->cls == C_TYPEDARRAY) {  // its indices are its elements and nothing else
      if (flags) *flags = static_cast<TypedArrayObj*>(o)->buf->immutable ? P_ENUM : P_DATA;
      return ta_get_index(*this, o, k.index, out) ? 1 : 0;
    }
  } else if (k.atom == a_length) {
    if (o->cls == C_ARRAY) {
      out = Value::number(static_cast<double>(static_cast<Array*>(o)->elems.size()));
      if (flags) *flags = static_cast<Array*>(o)->frozen || static_cast<Array*>(o)->fixed_len ? 0 : P_WRITABLE;
      return 1;
    }
    if (o->cls == C_STRING) {
      out = Value::number(static_cast<double>(as_str(static_cast<Wrapper*>(o)->prim)->s.size()));
      if (flags) *flags = 0;
      return 1;
    }
  }
  if (ta_no_element(o, k)) return 0;
  Prop* p = find_own(o, k.is_index ? atom_of(k) : k.atom);
  if (!p) return 0;
  out = p->v;
  if (flags) *flags = p->flags;
  return p->flags & P_ACCESSOR ? 2 : 1;
}

Object* StateImpl::proto_of(Value v) {
  switch (v.t) {
    case T_OBJ: return as_obj(v);
    case T_STR: return string_proto;
    case T_NUM: return number_proto;
    case T_BOOL: return boolean_proto;
    case T_SYM: return symbol_proto;
    case T_BIGINT: return bigint_proto;
    default: return nullptr;
  }
}

static std::string key_text(StateImpl& I, const Key& k) {
  GcObj* a = I.atom_of(k);
  if (a->gk == G_SYM) return "Symbol()";
  return utf16_to_utf8(static_cast<Str*>(a)->s);
}

int StateImpl::get_prop(Value base, const Key& k, Value& out, Value* getter) {
  Object* o;
  if (base.t == T_OBJ) {
    o = as_obj(base);
  } else if (base.t == T_STR) {
    Str* s = as_str(base);
    if (k.is_index) {
      if (k.index < s->s.size()) {
        out = sv(char_str(s->s[k.index]));
        return 1;
      }
    } else if (k.atom == a_length) {
      out = Value::number(static_cast<double>(s->s.size()));
      return 1;
    }
    o = string_proto;
  } else {
    o = proto_of(base);
    if (!o) {
      throw_type("Cannot read properties of %s (reading '%s')", base.t == T_NULL ? "null" : "undefined", key_text(*this, k).c_str());
      return -1;
    }
  }
  return get_from(o, k, base, out, getter);
}

int StateImpl::get_from(Object* o, const Key& k, Value receiver, Value& out, Value* getter) {
  for (; o; o = o->proto) {
    if (o->is_proxy) {
      Value extra[2] = {key_value(k), receiver};
      return px_call(o, "pxGet", extra, 2, out) ? 1 : -1;
    }
    int r = get_own(o, k, out);
    if (r == 1) return 1;
    if (r == 0) {
      if (o->cls == C_TYPEDARRAY && (k.is_index || ta_no_element(o, k))) break;  // an element a typed array has not is not looked up further
      const Look* e = look_above(o, k);
      if (!e) continue;
      if (e->at < 0) break;
      const Prop& p = e->holder->props[static_cast<std::size_t>(e->at)];
      out = p.v;
      if (!(p.flags & P_ACCESSOR)) return 1;
      r = 2;
    }
    if (r == 2) {
      Accessor* acc = static_cast<Accessor*>(out.p);
      if (acc->get.is_undefined()) {
        out = Value();
        return 1;
      }
      if (getter) {
        *getter = acc->get;
        return 2;
      }
      Value fn = acc->get;
      return call(fn, receiver, nullptr, 0, out) ? 1 : -1;
    }
  }
  out = Value();
  return 0;
}

bool StateImpl::set_array_length(Array* a, Value v, bool& ok) {
  double d, again;
  if (!to_number(v, again) || !to_number(v, d)) return false;  // ArraySetLength converts it twice (ToUint32, ToNumber)
  std::uint32_t n = 0;
  if (!(d == 4294967295.0) && !is_index_num(d, n)) return throw_error("RangeError", "Invalid array length");
  std::size_t have = a->elems.size();
  ok = true;
  if (a->frozen || a->fixed_len) {
    ok = d == static_cast<double>(have);
    return true;
  }
  if (d > kMaxElems) return throw_error("RangeError", "Array length %.0f is past what nfcast-js stores", d);
  if (n < have && a->sparse) {  // from the end down to an element that cannot be deleted
    std::uint32_t keep = n;
    std::vector<GcObj*> gone;
    for (Prop& p : a->props) {
      if (p.key->gk != G_STR) continue;
      Key k = key_of(static_cast<Str*>(p.key));
      if (!k.is_index || k.index < n) continue;
      if (!(p.flags & P_CONFIG)) keep = std::max(keep, k.index + 1);
    }
    for (Prop& p : a->props) {
      if (p.key->gk != G_STR) continue;
      Key k = key_of(static_cast<Str*>(p.key));
      if (k.is_index && k.index >= keep) gone.push_back(p.key);
    }
    for (GcObj* g : gone) remove_prop(a, g);
    ok = keep == n;
    n = keep;
  }
  if (a->sealed && n < have) n = static_cast<std::uint32_t>(have), ok = false;
  a->elems.resize(n, Value::uninit());
  return true;
}

static bool store_elem(StateImpl& I, Array* a, std::uint32_t i, Value v) {
  if (i >= a->elems.size()) {
    if (a->fixed_len) return I.throw_type("Cannot add property %u, the array's length is not writable", static_cast<unsigned>(i));
    if (i > kMaxElems) return I.throw_error("RangeError", "Array index %u is past what nfcast-js stores", static_cast<unsigned>(i));
    a->elems.resize(static_cast<std::size_t>(i) + 1, Value::uninit());
  }
  a->elems[i] = v;
  return true;
}

// A write that cannot be made: an error in strict code, nothing in sloppy code.
static int refused(StateImpl& I, bool strict, const char* fmt, const Key& k) {
  if (!strict) return 1;
  I.throw_type(fmt, key_text(I, k).c_str());
  return -1;
}

int StateImpl::px_set(Object* o, const Key& k, Value v, Value receiver) {
  Value extra[3] = {key_value(k), v, receiver}, r;
  if (!px_call(o, "pxSet", extra, 3, r)) return -1;
  return truthy(r) ? 1 : 0;
}

int StateImpl::put_prop(Value base, const Key& k, Value v, Value* setter) {
  bool strict = strict_put;
  strict_put = false;
  if (base.t != T_OBJ) {
    Object* o = proto_of(base);
    if (!o) {
      throw_type("Cannot set properties of %s (setting '%s')", base.t == T_NULL ? "null" : "undefined", key_text(*this, k).c_str());
      return -1;
    }
    GcObj* atom = atom_of(k);
    for (; o; o = o->proto) {
      if (o->is_proxy) {
        int r = px_set(o, k, v, base);
        return r ? r : refused(*this, strict, "'set' on proxy: trap returned falsish for property '%s'", k);
      }
      Prop* p = find_own(o, atom);
      if (p && (p->flags & P_ACCESSOR)) {
        Accessor* acc = static_cast<Accessor*>(p->v.p);
        if (acc->set.is_undefined()) return refused(*this, strict, "Cannot set property %s which has only a getter", k);
        Value fn = acc->set, ignored;
        return call(fn, base, &v, 1, ignored) ? 1 : -1;
      }
    }
    return refused(*this, strict, "Cannot create property '%s' on a primitive value", k);
  }
  Object* o = as_obj(base);
  if (o->is_proxy) {
    int r = px_set(o, k, v, base);
    return r ? r : refused(*this, strict, "'set' on proxy: trap returned falsish for property '%s'", k);
  }
  if (o->cls == C_TYPEDARRAY && static_cast<TypedArrayObj*>(o)->buf->immutable && (k.is_index || ta_no_element(o, k))) return refused(*this, strict, "Cannot assign to read only property '%s' of object", k);
  if (k.is_index && o->cls == C_TYPEDARRAY) return ta_put_index(*this, o, k.index, v) ? 1 : -1;
  if (ta_no_element(o, k)) return ta_put_index(*this, o, 0xffffffffu, v) ? 1 : -1;  // the value is converted, nothing is stored
  if (has_elems(o)) {
    Array* a = static_cast<Array*>(o);
    if (k.is_index && !a->sparse) {
      bool fresh = k.index >= a->elems.size() || a->elems[k.index].is_uninit();
      if (a->frozen) return refused(*this, strict, "Cannot assign to read only property '%s' of object", k);
      // A hole reads through the prototype chain: an inherited setter or read-only property decides the write.
      bool plain = !fresh || !a->proto || ((a->proto == array_proto || a->proto == object_proto) && !static_cast<Array*>(array_proto)->sparse && !object_proto_indexed);
      if (plain) {
        if (fresh && (!a->extensible || (a->fixed_len && k.index >= a->elems.size()))) return refused(*this, strict, "Cannot add property %s, object is not extensible", k);
        return store_elem(*this, a, k.index, v) ? 1 : -1;
      }
    } else if (!k.is_index && k.atom == a_length && o->cls == C_ARRAY) {
      bool ok;
      if (!set_array_length(a, v, ok)) return -1;
      if (a->frozen || a->fixed_len) ok = false;
      return ok ? 1 : refused(*this, strict, "Cannot assign to read only property '%s' of object", k);
    }
  }
  GcObj* atom = k.is_index ? atom_of(k) : k.atom;
  for (Object* p = o; p; p = p->proto) {
    if (p->is_proxy) {
      int r = px_set(p, k, v, base);
      return r ? r : refused(*this, strict, "'set' on proxy: trap returned falsish for property '%s'", k);
    }
    Value cur;
    std::uint8_t fl = 0;
    int have = get_own(p, k, cur, &fl);
    // A typed array ends the search for some names: it is asked below.
    if (const Look* e = have || p->cls == C_TYPEDARRAY ? nullptr : look_above(p, k)) {
      if (e->at < 0) break;
      const Prop& there = e->holder->props[static_cast<std::size_t>(e->at)];
      cur = there.v;
      fl = there.flags;
      have = fl & P_ACCESSOR ? 2 : 1;
      p = e->holder;
    }
    if (!have) {
      if (p != o && p->cls == C_TYPEDARRAY && (k.is_index || ta_no_element(p, k))) return static_cast<TypedArrayObj*>(p)->buf->immutable ? refused(*this, strict, "Cannot assign to read only property '%s' of object", k) : 1;  // no such element: nothing is stored
      continue;
    }
    if (have == 2) {
      Accessor* acc = static_cast<Accessor*>(cur.p);
      if (acc->set.is_undefined()) return refused(*this, strict, "Cannot set property %s which has only a getter", k);
      if (setter) {
        *setter = acc->set;
        return 2;
      }
      Value fn = acc->set, ignored;
      return call(fn, base, &v, 1, ignored) ? 1 : -1;
    }
    if (!(fl & P_WRITABLE)) return refused(*this, strict, "Cannot assign to read only property '%s' of object", k);
    if (p == o) {
      if (k.is_index && has_elems(o)) {
        Array* a = static_cast<Array*>(o);
        write_through(a, k.index, &v, false);
        if (k.index < a->elems.size() && !a->elems[k.index].is_uninit()) {
          a->elems[k.index] = v;
          return 1;
        }
      }
      Prop* pr = find_own(o, atom);
      if (pr) {
        pr->v = v;
        return 1;
      }
      return 1;  // a String object's characters and length: not writable, caught above
    }
    break;
  }
  if (!o->extensible) return refused(*this, strict, "Cannot add property %s, object is not extensible", k);
  if (k.is_index && has_elems(o)) return store_elem(*this, static_cast<Array*>(o), k.index, v) ? 1 : -1;
  if (k.is_index && (o == object_proto || o == array_proto)) object_proto_indexed = true;
  add_prop(o, atom, v, P_DATA);
  return 1;
}

bool StateImpl::put_strict(Value base, const Key& k, Value v) {
  strict_put = true;
  return put_prop(base, k, v) >= 0;
}

bool StateImpl::has_own(Object* o, const Key& k) {
  Value v;
  return get_own(o, k, v) != 0;
}

int StateImpl::has_prop3(Object* o, const Key& k) {
  for (; o; o = o->proto) {
    if (o->is_proxy) {
      Value kv = key_value(k), r;
      if (!px_call(o, "pxHas", &kv, 1, r)) return -1;
      return truthy(r);
    }
    if (has_own(o, k)) return 1;
    if (o->cls == C_TYPEDARRAY && (k.is_index || ta_no_element(o, k))) return 0;
  }
  return 0;
}

bool StateImpl::delete_prop(Object* o, const Key& k, bool& ok) {
  ok = true;
  if (o->is_proxy) {
    Value kv = key_value(k), r;
    if (!px_call(o, "pxDelete", &kv, 1, r)) return false;
    ok = truthy(r);
    return true;
  }
  if (k.is_index && o->cls == C_TYPEDARRAY) {
    ok = k.index >= ta_length(o);
    return true;
  }
  if (ta_no_element(o, k)) return true;
  if (k.is_index && has_elems(o)) {
    Array* a = static_cast<Array*>(o);
    if (k.index < a->elems.size() && !a->elems[k.index].is_uninit()) {
      if (a->frozen || (!a->extensible && a->sealed)) {
        ok = false;
        return true;
      }
      write_through(a, k.index, nullptr, true);
      a->elems[k.index] = Value::uninit();
      return true;
    }
    if (!a->sparse) return true;
  }
  GcObj* atom = k.is_index ? atom_of(k) : k.atom;
  if (o->cls == C_ARRAY && atom == a_length) {
    ok = false;
    return true;
  }
  if (o->cls == C_STRING) {
    Value ignored;
    if (get_own(o, k, ignored) && !find_own(o, atom)) {
      ok = false;
      return true;
    }
  }
  Prop* p = find_own(o, atom);
  if (!p) return true;
  if (!(p->flags & P_CONFIG)) {
    ok = false;
    return true;
  }
  if (k.is_index && o->cls == C_ARGUMENTS) write_through(static_cast<Array*>(o), k.index, nullptr, true);
  remove_prop(o, atom);
  return true;
}

bool StateImpl::define_own(Object* o, const Key& k, Value v, std::uint8_t flags) {
  if (o->is_proxy) {
    Object* d = new_object();
    Value extra[2] = {key_value(k), ov(d)}, r;
    if (flags & P_ACCESSOR) {
      add_prop(d, a_get, static_cast<Accessor*>(v.p)->get, P_DATA);
      add_prop(d, a_set, static_cast<Accessor*>(v.p)->set, P_DATA);
    } else {
      add_prop(d, a_value, v, P_DATA);
      add_prop(d, a_writable, Value::boolean(flags & P_WRITABLE), P_DATA);
    }
    add_prop(d, a_enumerable, Value::boolean(flags & P_ENUM), P_DATA);
    add_prop(d, a_configurable, Value::boolean(flags & P_CONFIG), P_DATA);
    if (!px_call(o, "pxDefine", extra, 2, r)) return false;
    return truthy(r) || throw_type("'defineProperty' on proxy: trap returned falsish");
  }
  if (ta_no_element(o, k)) return throw_type("Invalid typed array index");
  if (k.is_index && o->cls == C_TYPEDARRAY) {
    if (k.index >= ta_length(o)) return throw_type("Invalid typed array index");
    if ((flags & P_ACCESSOR) || (flags & P_DATA) != P_DATA) return throw_type("Cannot redefine a typed array element");
    return ta_put_index(*this, o, k.index, v);
  }
  if (k.is_index && has_elems(o)) {
    Array* a = static_cast<Array*>(o);
    if (flags == P_DATA && !a->sparse) return store_elem(*this, a, k.index, v);
    write_through(a, k.index, flags & P_ACCESSOR ? nullptr : &v, (flags & P_ACCESSOR) || !(flags & P_WRITABLE));
    // An element with attributes, or an accessor: kept as a property, with a hole in its place among the elements.
    if (k.index >= a->elems.size()) {
      if (!store_elem(*this, a, k.index, Value::uninit())) return false;
    } else {
      a->elems[k.index] = Value::uninit();
    }
    if (flags == P_DATA) {
      remove_prop(a, atom_of(k));
      a->elems[k.index] = v;
      return true;
    }
    a->sparse = true;
  } else if (!k.is_index && k.atom == a_length && o->cls == C_ARRAY) {
    bool ok;
    return set_array_length(static_cast<Array*>(o), v, ok) && (ok || throw_type("Cannot redefine property: length"));
  }
  if (k.is_index && (o == object_proto || o == array_proto)) object_proto_indexed = true;
  GcObj* atom = k.is_index ? atom_of(k) : k.atom;
  Prop* p = find_own(o, atom);
  if (p) {
    p->v = v;
    p->flags = flags;
  } else {
    add_prop(o, atom, v, flags);
  }
  return true;
}

bool StateImpl::own_keys(Object* o, Values& out, bool only_enumerable, bool strings, bool symbols) {
  if (o->is_proxy) {
    Value r;
    if (!px_call(o, "pxKeys", nullptr, 0, r)) return false;
    Values keys = static_cast<Array*>(as_obj(r))->elems;  // the helper returns a fresh array
    std::size_t base = out.size();
    out.push_back(r);  // kept alive while the descriptors below are asked for
    auto failed = [&] { return out.resize(base), false; };
    for (Value kv : keys) {
      if (kv.t == T_STR ? !strings : !symbols) continue;
      if (kv.t == T_STR) kv = sv(intern(as_str(kv)->s));
      if (only_enumerable) {
        Key k;
        Value v;
        std::uint8_t fl = 0;
        if (!to_key(kv, k)) return failed();
        int have = get_own(o, k, v, &fl);
        if (have < 0) return failed();
        if (!have || !(fl & P_ENUM)) continue;
      }
      out.push_back(kv);
    }
    out.erase(out.begin() + static_cast<std::ptrdiff_t>(base));
    return true;
  }
  if (o->cls == C_FUNCTION && !static_cast<Function*>(o)->materialized) materialize(static_cast<Function*>(o));
  if (o == global && !only_enumerable && strings) make_temporal();
  if (strings) {
    char buf[16];
    std::size_t first = out.size();
    if (has_elems(o)) {
      Array* a = static_cast<Array*>(o);
      for (std::size_t i = 0; i < a->elems.size(); i++)
        if (!a->elems[i].is_uninit()) {
          snprintf(buf, sizeof buf, "%u", static_cast<unsigned>(i));
          out.push_back(sv(intern_ascii(buf)));
        }
    } else if (o->cls == C_TYPEDARRAY) {
      for (std::size_t i = 0, n = ta_length(o); i < n; i++) {
        snprintf(buf, sizeof buf, "%u", static_cast<unsigned>(i));
        out.push_back(sv(intern_ascii(buf)));
      }
    } else if (o->cls == C_STRING) {
      std::size_t n = as_str(static_cast<Wrapper*>(o)->prim)->s.size();
      for (std::size_t i = 0; i < n; i++) {
        snprintf(buf, sizeof buf, "%u", static_cast<unsigned>(i));
        out.push_back(sv(intern_ascii(buf)));
      }
    }
    // Index-like names first, ascending; then the others in the order they were made.
    std::vector<std::pair<std::uint32_t, Str*>> idx;
    for (Prop& p : o->props) {
      if (p.key->gk != G_STR || (only_enumerable && !(p.flags & P_ENUM))) continue;
      Str* s = static_cast<Str*>(p.key);
      if (!s->s.empty() && s->s[0] >= '0' && s->s[0] <= '9') {
        Key k = key_of(s);
        if (k.is_index) idx.push_back({k.index, s});
      }
    }
    if (!idx.empty()) {  // an array holds some of its elements as properties
      for (std::size_t i = first; i < out.size(); i++) idx.push_back({key_of(as_str(out[i])).index, as_str(out[i])});
      out.resize(first);
    }
    std::sort(idx.begin(), idx.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
    for (auto& e : idx) out.push_back(sv(e.second));
    if (!only_enumerable && (o->cls == C_ARRAY || o->cls == C_STRING)) out.push_back(sv(a_length));
    for (Prop& p : o->props) {
      if (p.key->gk != G_STR || (only_enumerable && !(p.flags & P_ENUM))) continue;
      Str* s = static_cast<Str*>(p.key);
      if (!idx.empty() && !s->s.empty() && s->s[0] >= '0' && s->s[0] <= '9' && key_of(s).is_index) continue;
      out.push_back(sv(s));
    }
  }
  if (symbols)
    for (Prop& p : o->props)
      if (p.key->gk == G_SYM && !static_cast<Symbol*>(p.key)->priv && !(only_enumerable && !(p.flags & P_ENUM))) out.push_back(mk(T_SYM, p.key));
  return true;
}

// ---- conversions ----

bool StateImpl::truthy(Value v) {
  switch (v.t) {
    case T_BOOL: return v.b;
    case T_NUM: return v.n == v.n && v.n != 0;
    case T_STR: return !as_str(v)->s.empty();
    case T_OBJ:
    case T_SYM: return true;
    case T_BIGINT: return bigint_truthy(v);
    default: return false;
  }
}

bool StateImpl::to_primitive(Value v, int hint, Value& out) {
  if (v.t != T_OBJ) {
    out = v;
    return true;
  }
  Value exotic;
  if (!get(v, sym_toPrimitive, exotic)) return false;
  if (!exotic.is_nullish()) {
    if (!is_callable(exotic)) return throw_type("Symbol.toPrimitive is not a function");
    Value h = sv(hint == 1 ? a_number : hint == 2 ? a_string : intern_ascii("default"));
    if (!call(exotic, v, &h, 1, out)) return false;
    if (out.t == T_OBJ) return throw_type("Cannot convert object to primitive value");
    return true;
  }
  Str* order[2] = {hint == 2 ? a_toString : a_valueOf, hint == 2 ? a_valueOf : a_toString};
  for (Str* name : order) {
    Value f;
    if (!get(v, name, f)) return false;
    if (!is_callable(f)) continue;
    Value r;
    if (!call(f, v, nullptr, 0, r)) return false;
    if (r.t != T_OBJ) {
      out = r;
      return true;
    }
  }
  return throw_type("Cannot convert object to primitive value");
}

static bool is_js_space(char16_t c) {
  return c == ' ' || (c >= 9 && c <= 13) || c == 0xa0 || c == 0xfeff || c == 0x2028 || c == 0x2029 || c == 0x1680 ||
         (c >= 0x2000 && c <= 0x200a) || c == 0x202f || c == 0x205f || c == 0x3000;
}

double StateImpl::str_to_num(std::u16string_view w) {
  std::size_t b = 0, e = w.size();
  while (b < e && is_js_space(w[b])) b++;
  while (e > b && is_js_space(w[e - 1])) e--;
  if (b == e) return 0;
  std::string s;
  for (std::size_t i = b; i < e; i++) {
    if (w[i] >= 0x80) return NAN;
    s.push_back(static_cast<char>(w[i]));
  }
  if (s.size() > 2 && s[0] == '0') {
    int radix = s[1] == 'x' || s[1] == 'X' ? 16 : s[1] == 'o' || s[1] == 'O' ? 8 : s[1] == 'b' || s[1] == 'B' ? 2 : 0;
    if (radix) {
      double r = 0;
      for (std::size_t i = 2; i < s.size(); i++) {
        char c = s[i];
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : 99;
        if (d >= radix) return NAN;
        r = r * radix + d;
      }
      return r;
    }
  }
  std::size_t i = 0;
  if (s[i] == '+' || s[i] == '-') i++;
  if (s.compare(i, std::string::npos, "Infinity") == 0) return s[0] == '-' ? -INFINITY : INFINITY;
  std::size_t digits = 0;
  while (i < s.size() && s[i] >= '0' && s[i] <= '9') i++, digits++;
  if (i < s.size() && s[i] == '.') {
    i++;
    while (i < s.size() && s[i] >= '0' && s[i] <= '9') i++, digits++;
  }
  if (!digits) return NAN;
  if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
    i++;
    if (i < s.size() && (s[i] == '+' || s[i] == '-')) i++;
    std::size_t ed = 0;
    while (i < s.size() && s[i] >= '0' && s[i] <= '9') i++, ed++;
    if (!ed) return NAN;
  }
  if (i != s.size()) return NAN;
  return strtod(s.c_str(), nullptr);
}

Str* StateImpl::num_to_str(double d) {
  if (d != d) return intern_ascii("NaN");
  if (d == INFINITY) return intern_ascii("Infinity");
  if (d == -INFINITY) return intern_ascii("-Infinity");
  char16_t ibuf[24];
  const std::u16string_view whole = int_digits(d, ibuf);
  if (!whole.empty()) {
    Key k;
    k.is_index = d >= 0 && d < static_cast<double>(sizeof int_atoms / sizeof *int_atoms);
    if (!k.is_index) return new_str(whole);
    k.index = static_cast<std::uint32_t>(d);
    return static_cast<Str*>(atom_of(k));
  }
  char buf[48];
  // The shortest digits that read back as D, then ECMAScript's Number::toString layout.
#if defined(__cpp_lib_to_chars) && __cpp_lib_to_chars >= 201611L
  *std::to_chars(buf, buf + sizeof buf - 1, d, std::chars_format::scientific).ptr = '\0';
#else
  for (int prec = 1; prec <= 17; prec++) {
    snprintf(buf, sizeof buf, "%.*e", prec - 1, d);
    if (strtod(buf, nullptr) == d) break;
  }
#endif
  std::string digits, out;
  const char* p = buf;
  if (*p == '-') out.push_back('-'), p++;
  for (; *p && *p != 'e'; p++)
    if (*p != '.') digits.push_back(*p);
  int n = atoi(p + 1) + 1;  // the value is 0.DIGITS x 10^n
  while (digits.size() > 1 && digits.back() == '0') digits.pop_back();
  int k = static_cast<int>(digits.size());
  if (k <= n && n <= 21) {
    out += digits + std::string(n - k, '0');
  } else if (0 < n && n <= 21) {
    out += digits.substr(0, n) + "." + digits.substr(n);
  } else if (-6 < n && n <= 0) {
    out += "0." + std::string(-n, '0') + digits;
  } else {
    out += digits.substr(0, 1);
    if (k > 1) out += "." + digits.substr(1);
    snprintf(buf, sizeof buf, "e%c%d", n - 1 < 0 ? '-' : '+', std::abs(n - 1));
    out += buf;
  }
  return new_str_utf8(out);
}

bool StateImpl::to_number(Value v, double& out) {
  switch (v.t) {
    case T_NUM: out = v.n; return true;
    case T_UNDEF: out = NAN; return true;
    case T_NULL: out = 0; return true;
    case T_BOOL: out = v.b; return true;
    case T_STR: out = str_to_num(as_str(v)->s); return true;
    case T_SYM: return throw_type("Cannot convert a Symbol value to a number");
    case T_BIGINT: return throw_type("Cannot convert a BigInt value to a number");
    default: {
      Value p;
      if (!to_primitive(v, 1, p)) return false;
      return to_number(p, out);
    }
  }
}

bool StateImpl::to_str(Value v, Str*& out) {
  switch (v.t) {
    case T_STR: out = as_str(v); return true;
    case T_NUM: out = num_to_str(v.n); return true;
    case T_UNDEF: out = a_undefined; return true;
    case T_NULL: out = a_null; return true;
    case T_BOOL: out = v.b ? a_true : a_false; return true;
    case T_SYM: return throw_type("Cannot convert a Symbol value to a string");
    case T_BIGINT: out = bigint_to_str(v, 10); return true;
    default: {
      Value p;
      if (!to_primitive(v, 2, p)) return false;
      return to_str(p, out);
    }
  }
}

bool StateImpl::to_object(Value v, Object*& out) {
  switch (v.t) {
    case T_OBJ: out = as_obj(v); return true;
    case T_STR: out = new_wrapper(C_STRING, string_proto, v); return true;
    case T_NUM: out = new_wrapper(C_NUMBER, number_proto, v); return true;
    case T_BOOL: out = new_wrapper(C_BOOLEAN, boolean_proto, v); return true;
    case T_SYM: out = new_wrapper(C_SYMBOL, symbol_proto, v); return true;
    case T_BIGINT: out = new_wrapper(C_BIGINT, bigint_proto, v); return true;
    default: return throw_type("Cannot convert undefined or null to object");
  }
}

bool StateImpl::to_int32(Value v, std::int32_t& out) {
  double d;
  if (v.t == T_NUM) d = v.n;
  else if (!to_number(v, d)) return false;
  out = num_to_int32(d);
  return true;
}

std::int32_t num_to_int32_slow(double d) {
  if (d != d || std::isinf(d)) return 0;
  double m = std::fmod(std::trunc(d), 4294967296.0);
  if (m < 0) m += 4294967296.0;
  return static_cast<std::int32_t>(static_cast<std::uint32_t>(m));
}

bool StateImpl::to_integer(Value v, double& out) {
  if (!to_number(v, out)) return false;
  out = out != out ? 0 : std::trunc(out);
  return true;
}

bool StateImpl::strict_equals(Value a, Value b) {
  if (a.t != b.t) return false;
  switch (a.t) {
    case T_NUM: return a.n == b.n;
    case T_BOOL: return a.b == b.b;
    case T_STR: return a.p == b.p || as_str(a)->s == as_str(b)->s;
    case T_OBJ:
    case T_SYM: return a.p == b.p;
    case T_BIGINT: return bigint_compare(a, b) == 0;
    default: return true;
  }
}

bool StateImpl::same_value_zero(Value a, Value b) {
  if (a.t == T_NUM && b.t == T_NUM && a.n != a.n && b.n != b.n) return true;
  return strict_equals(a, b);
}

bool StateImpl::loose_equals(Value a, Value b, bool& out) {
  for (;;) {
    if (a.t == b.t) {
      out = strict_equals(a, b);
      return true;
    }
    if (a.is_nullish() && b.is_nullish()) {
      out = true;
      return true;
    }
    if (a.is_nullish() || b.is_nullish()) {
      out = false;
      return true;
    }
    if (a.t == T_BOOL) a = Value::number(a.b);
    else if (b.t == T_BOOL) b = Value::number(b.b);
    else if (a.t == T_BIGINT && b.t == T_NUM) {
      out = bigint_compare(a, b) == 0;
      return true;
    } else if (a.t == T_NUM && b.t == T_BIGINT) {
      out = bigint_compare(b, a) == 0;
      return true;
    } else if ((a.t == T_BIGINT && b.t == T_STR) || (a.t == T_STR && b.t == T_BIGINT)) {
      Value parsed;
      out = bigint_from_text(as_str(a.t == T_STR ? a : b)->s, parsed) && bigint_compare(a.t == T_STR ? b : a, parsed) == 0;
      return true;
    }
    else if (a.t == T_NUM && b.t == T_STR) b = Value::number(str_to_num(as_str(b)->s));
    else if (a.t == T_STR && b.t == T_NUM) a = Value::number(str_to_num(as_str(a)->s));
    else if (a.t == T_OBJ && b.t != T_OBJ) {
      if (!to_primitive(a, 0, a)) return false;
    } else if (b.t == T_OBJ && a.t != T_OBJ) {
      if (!to_primitive(b, 0, b)) return false;
    } else {
      out = false;
      return true;
    }
  }
}

const char* StateImpl::type_of(Value v) {
  switch (v.t) {
    case T_UNDEF: return "undefined";
    case T_NULL: return "object";
    case T_BOOL: return "boolean";
    case T_NUM: return "number";
    case T_STR: return "string";
    case T_SYM: return "symbol";
    case T_BIGINT: return "bigint";
    default: return as_obj(v)->cls == C_FUNCTION ? "function" : "object";
  }
}

std::uint64_t hash_value(Value v) {
  switch (v.t) {
    case T_NUM: {
      double d = v.n == 0 ? 0 : v.n != v.n ? NAN : v.n;
      std::uint64_t bits;
      memcpy(&bits, &d, sizeof bits);
      if (d != d) bits = 0x7ff8000000000000ull;
      return bits * 0x9e3779b97f4a7c15ull;
    }
    case T_STR: {
      Str* s = as_str(v);
      if (!s->hash) {
        std::uint32_t h = 2166136261u;
        for (char16_t c : s->s) h = (h ^ c) * 16777619u;
        s->hash = h ? h : 1;
      }
      return s->hash;
    }
    case T_BOOL: return v.b ? 3 : 2;
    case T_OBJ:
    case T_SYM: return reinterpret_cast<std::uintptr_t>(v.p) * 0x9e3779b97f4a7c15ull;
    case T_BIGINT: {
      std::uint64_t h = static_cast<BigIntObj*>(v.p)->neg ? 7 : 11;
      for (std::uint32_t limb : static_cast<BigIntObj*>(v.p)->d) h = (h ^ limb) * 0x9e3779b97f4a7c15ull;
      return h;
    }
    default: return v.t;
  }
}

std::string StateImpl::inspect(Value v, int depth) {
  switch (v.t) {
    case T_STR: {
      std::string s = utf16_to_utf8(as_str(v)->s);
      return depth ? "'" + s + "'" : s;
    }
    case T_SYM: {
      Symbol* y = static_cast<Symbol*>(v.p);
      return "Symbol(" + (y->desc ? utf16_to_utf8(y->desc->s) : std::string()) + ")";
    }
    case T_BIGINT: return utf16_to_utf8(bigint_to_str(v, 10)->s) + "n";
    case T_OBJ: break;
    default: {
      Str* s;
      return to_str(v, s) ? utf16_to_utf8(s->s) : std::string("?");
    }
  }
  Object* o = as_obj(v);
  while (o->is_proxy) {  // its target, as in Node: an error's message must not run the traps
    o = static_cast<Function*>(o)->home;
    if (!o) return "<Revoked Proxy>";
  }
  if (o->cls == C_FUNCTION) {
    Function* f = static_cast<Function*>(o);
    return f->name && !f->name->s.empty() ? "[Function: " + utf16_to_utf8(f->name->s) + "]" : "[Function (anonymous)]";
  }
  if (o->cls == C_ERROR) {
    Prop* own = find_own(o, a_stack);  // a `stack` of its own if it was given one, else its trace (ERROR_STACK)
    if (!own || (own->flags & P_ACCESSOR) || own->v.t != T_STR) own = find_own(o, sym_stack);
    if (own && own->v.t == T_STR) return utf16_to_utf8(as_str(own->v)->s);
  }
  if (depth > 2) return o->cls == C_ARRAY ? "[Array]" : "[Object]";
  std::string r;
  if (o->cls == C_ARRAY) {
    Array* a = static_cast<Array*>(o);
    if (a->elems.empty()) return "[]";
    r = "[ ";
    for (std::size_t i = 0; i < a->elems.size(); i++) {
      if (i) r += ", ";
      r += a->elems[i].is_uninit() ? "<empty>" : inspect(a->elems[i], depth + 1);
    }
    return r + " ]";
  }
  Values keys;
  // A proxy's trap may throw: that is not what is being reported, and KEYS is not a list of names then.
  bool had = has_exc;
  Value was = exc;
  auto trapped = [&] {
    has_exc = had;
    exc = was;
    return std::string("[Object]");
  };
  if (!own_keys(o, keys, true, true, false)) return trapped();
  if (keys.empty()) return "{}";
  r = "{ ";
  for (std::size_t i = 0; i < keys.size(); i++) {
    if (i) r += ", ";
    Value pv;
    std::uint8_t fl = 0;
    int k = get_own(o, key_of(as_str(keys[i])), pv, &fl);
    if (k < 0) return trapped();
    r += utf16_to_utf8(as_str(keys[i])->s) + ": " + (k == 2 ? std::string("[Getter/Setter]") : inspect(pv, depth + 1));
  }
  return r + " }";
}

// ---- iteration ----

static bool get_prop_at(StateImpl& I, Value o, std::size_t i, Value& v) {
  v = Value();
  return I.get_prop(o, I.key_index(static_cast<std::uint32_t>(i)), v) >= 0;
}

bool StateImpl::iter_step(IterObj* it, Value& out, bool& done) {
  done = it->done;
  if (done) {  // one that ended stays so
    out = Value();
    return true;
  }
  switch (it->mode) {
    case IT_ARRAY: {
      Object* o = as_obj(it->target);
      std::size_t i = it->pos, n = 0;
      Value v = Value::uninit();
      if (o->cls == C_ARRAY) {
        Values& e = static_cast<Array*>(o)->elems;
        n = e.size();
        if (i < n) v = e[i];
      } else if (o->cls == C_TYPEDARRAY) {
        if (ta_out_of_bounds(static_cast<TypedArrayObj*>(o))) return throw_type("Cannot iterate over a typed array that is detached or out of bounds");
        n = ta_length(o);
      } else {
        Value lv;
        double len;
        if (!get(it->target, a_length, lv) || !to_integer(lv, len)) return false;
        n = len <= 0 ? 0 : static_cast<std::size_t>(std::min(len, 9007199254740991.0));
      }
      if (i >= n) break;
      it->pos = i + 1;
      if (v.is_uninit() && it->what != IW_KEYS && !get_prop_at(*this, it->target, i, v)) return false;
      if (it->what == IW_KEYS) {
        out = Value::number(static_cast<double>(i));
      } else if (it->what == IW_VALUES) {
        out = v;
      } else {
        Array* pair = new_array(2);
        pair->elems[0] = Value::number(static_cast<double>(i));
        pair->elems[1] = v;
        out = ov(pair);
      }
      return true;
    }
    case IT_STRING: {
      std::u16string_view s = as_str(it->target)->s;
      if (it->pos >= s.size()) break;
      std::size_t n = 1;
      char16_t c = s[it->pos];
      if (c >= 0xd800 && c < 0xdc00 && it->pos + 1 < s.size() && s[it->pos + 1] >= 0xdc00 && s[it->pos + 1] < 0xe000) n = 2;
      out = sv(new_str(s.substr(it->pos, n)));
      it->pos += n;
      return true;
    }
    case IT_MAP: {
      MapObj* m = static_cast<MapObj*>(as_obj(it->target));
      while (it->pos < m->entries.size() && m->entries[it->pos].k.is_uninit()) it->pos++;
      if (it->pos >= m->entries.size()) break;
      MapObj::Entry& e = m->entries[it->pos++];
      if (it->what == IW_KEYS) {
        out = e.k;
      } else if (it->what == IW_VALUES) {
        out = m->cls == C_SET ? e.k : e.v;
      } else {
        Array* pair = new_array(2);
        pair->elems[0] = e.k;
        pair->elems[1] = m->cls == C_SET ? e.k : e.v;
        out = ov(pair);
      }
      return true;
    }
    case IT_USER: break;  // stepped by iter_next
    case IT_TYPED: {
      Object* t = as_obj(it->target);
      if (ta_out_of_bounds(static_cast<TypedArrayObj*>(t))) return throw_type("Cannot iterate a detached or out-of-bounds typed array");
      if (it->pos >= ta_length(t)) break;
      std::size_t i = it->pos++;
      Value v;
      ta_get_index(*this, t, static_cast<std::uint32_t>(i), v);
      if (it->what == IW_KEYS) {
        out = Value::number(static_cast<double>(i));
      } else if (it->what == IW_VALUES) {
        out = v;
      } else {
        Array* pair = new_array(2);
        pair->elems[0] = Value::number(static_cast<double>(i));
        pair->elems[1] = v;
        out = ov(pair);
      }
      return true;
    }
    case IT_KEYS: {
      Object* o = as_obj(it->target);
      while (it->pos < it->keys.size()) {
        Value k = it->keys[it->pos++];
        if (has_prop(o, key_of(as_str(k)))) {  // a key deleted during the loop is skipped
          out = k;
          return true;
        }
      }
      break;
    }
  }
  done = it->done = true;
  out = Value();
  return true;
}

bool StateImpl::iter_open(Value v, IterObj*& out) {
  if (v.t == T_STR && plain_string_iteration()) {
    out = new_iter(IT_STRING, IW_VALUES, v);
    return true;
  }
  if (v.t == T_OBJ) {
    Object* o = as_obj(v);
    if (o->cls == C_ITER) {
      out = static_cast<IterObj*>(o);
      return true;
    }
    // An array whose iteration nobody replaced is walked directly.
    if ((o->cls == C_ARRAY || o->cls == C_ARGUMENTS) && !static_cast<Array*>(o)->sparse) {
      Value m;
      if (!get(v, sym_iterator, m)) return false;
      Prop* step = find_own(iter_proto, a_next);
      // the method the arrays started with (array_values), not whatever Array.prototype has now
      if (m.t == T_OBJ && m.p == array_values.p && step && step->v.t == T_OBJ && static_cast<Function*>(as_obj(step->v))->fkind == F_NATIVE) {
        out = new_iter(IT_ARRAY, IW_VALUES, v);
        return true;
      }
    }
  }
  if (v.is_nullish()) return throw_type("%s is not iterable", inspect(v, 1).c_str());
  Value f, it, next;
  if (!get(v, sym_iterator, f)) return false;
  if (!is_callable(f)) return throw_type("%s is not iterable", inspect(v, 1).c_str());
  if (!call(f, v, nullptr, 0, it)) return false;
  if (it.t != T_OBJ) return throw_type("Result of the Symbol.iterator method is not an object");
  if (!get(it, a_next, next)) return false;
  out = new_iter(IT_USER, IW_VALUES, it);
  out->keys.push_back(next);
  return true;
}

bool StateImpl::iter_next(IterObj* it, Value& out, bool& done) {
  if (it->mode != IT_USER) {
    return iter_step(it, out, done);
  }
  out = Value();
  done = true;
  if (it->done) return true;
  it->done = true;  // until the step is known to have given a value
  Value r, d;
  if (!call(it->keys[0], it->target, nullptr, 0, r)) return false;
  if (r.t != T_OBJ) return throw_type("Iterator result %s is not an object", inspect(r, 1).c_str());
  if (!get(r, a_done, d)) return false;
  if (truthy(d)) return true;
  if (!get(r, a_value, out)) return false;
  it->done = done = false;
  return true;
}

bool StateImpl::iter_close(Value itv, bool quiet) {
  if (itv.t != T_OBJ) return true;
  Object* o = as_obj(itv);
  if (o->cls == C_ITER) {
    IterObj* it = static_cast<IterObj*>(o);
    if (it->mode != IT_USER || it->done) return true;
    it->done = true;
    itv = it->target;
  }
  Value saved = exc, m, r;
  bool had = has_exc;
  bool ok = get(itv, intern_ascii("return"), m);
  if (ok && !m.is_nullish()) {
    ok = is_callable(m) ? call(m, itv, nullptr, 0, r) : throw_type("The iterator's return is not a function");
    if (ok && !quiet && r.t != T_OBJ) ok = throw_type("Iterator result %s is not an object", inspect(r, 1).c_str());
  }
  if (quiet) {
    exc = saved;
    has_exc = had;
    return true;
  }
  return ok;
}

bool StateImpl::iterate(Value v, Values& out) {
  if (v.t == T_STR && plain_string_iteration()) {
    IterObj tmp;
    tmp.mode = IT_STRING;
    tmp.target = v;
    for (;;) {
      Value x;
      bool done;
      if (!iter_step(&tmp, x, done)) return false;
      if (done) return true;
      out.push_back(x);
    }
  }
  if (v.t == T_OBJ) {
    Object* o = as_obj(v);
    if (has_elems(o)) {
      Value m;
      if (!get(v, sym_iterator, m)) return false;
      if (m.t == T_OBJ && m.p == array_values.p && native_next(iter_proto, get_data(iter_proto, a_next)) && !proto_indexed() && !static_cast<Array*>(o)->sparse && elems_exact(static_cast<Array*>(o))) {
        for (Value& e : static_cast<Array*>(o)->elems) out.push_back(e.is_uninit() ? Value() : e);
        return true;
      }
    }
    if (o->cls == C_ITER && o->props.empty() && o->proto && native_next(o->proto, get_data(o->proto, a_next))) {
      for (;;) {
        Value x;
        bool done;
        if (!iter_step(static_cast<IterObj*>(o), x, done)) return false;
        if (done) return true;
        out.push_back(x);
      }
    }
  }
  Value f;
  if (v.is_nullish() || !get(v, sym_iterator, f)) {
    if (!has_exc) throw_type("%s is not iterable", inspect(v, 1).c_str());
    return false;
  }
  if (!is_callable(f)) return throw_type("%s is not iterable", inspect(v, 1).c_str());
  Value it, next;
  if (!call(f, v, nullptr, 0, it)) return false;
  if (it.t != T_OBJ) return throw_type("Result of the Symbol.iterator method is not an object");
  if (!get(it, a_next, next)) return false;
  if (as_obj(it)->cls == C_ITER && as_obj(it)->props.empty() && native_next(as_obj(it)->proto, next)) return iterate(it, out);
  for (;;) {
    Value r, d, x;
    if (!call(next, it, nullptr, 0, r)) return false;
    if (r.t != T_OBJ) return throw_type("Iterator result %s is not an object", inspect(r, 1).c_str());
    if (!get(r, a_done, d)) return false;
    if (truthy(d)) return true;
    if (!get(r, a_value, x)) return false;
    if (out.size() >= kMaxElems / 2) return throw_error("RangeError", "Invalid array length");
    out.push_back(x);
  }
}

// ---- errors ----

bool StateImpl::throw_value(Value v) {
  exc = v;
  has_exc = true;
  return false;
}

Object* StateImpl::error_proto_of(std::string_view type) {
  for (auto& e : error_protos)
    if (e.first == type) return e.second;
  return error_proto;
}

void StateImpl::stack_trace(std::u16string& r) {
  int n = 0;
  for (Frame* f = fp; frames && f > frames && n < 16; f--, n++) {
    FuncProto* c = f->code;
    std::size_t at = f->pc - c->code.data();
    int line = at > 0 && at <= c->lines.size() ? c->lines[at - 1] : 0;
    if (c->at.empty()) {
      std::u16string t = u"\n    at ";
      if (c->is_script) t += u"<script>";
      else if (c->name && !c->name->s.empty()) t += c->name->s;
      else if (c->label) t += c->label->s;
      else t += u"<anonymous>";
      t += u" (";
      if (c->filename) t += utf8_to_utf16(*c->filename);
      else t += u'?';
      t += u':';
      c->at = std::move(t);
    }
    r += c->at;
    append_int(r, line);
    r += u')';
  }
}

Object* StateImpl::new_error(Object* proto, Str* msg) {
  Object* e = new_object(proto);
  e->cls = C_ERROR;
  if (msg) add_prop(e, a_message, sv(msg), P_WRITABLE | P_CONFIG);
  return e;
}

bool StateImpl::throw_error(const char* type, const char* fmt, ...) {
  char buf[512];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  Str* msg = new_str_utf8(buf);
  Object* e = new_error(error_proto_of(type), msg);
  std::u16string text;
  text.reserve(512);
  while (*type) text += static_cast<char16_t>(*type++);  // ASCII
  text += u": ";
  text += msg->s.get();
  stack_trace(text);
  add_prop(e, sym_stack, sv(new_str(std::move(text))), 0);
  return throw_value(ov(e));
}

bool StateImpl::throw_type(const char* fmt, ...) {
  char buf[512];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  return throw_error("TypeError", "%s", buf);
}

static void* object_ctor_of(StateImpl& I) {
  Prop* p = I.find_own(I.object_proto, I.intern_ascii("constructor"));
  return p ? p->v.p : nullptr;
}

Result StateImpl::error_result() {
  Result r;
  if (!has_exc) return r;
  r.status = Result::Error;
  Value e = exc;
  r.value = e;
  has_exc = false;
  int pin = S.pin(e);
  if (e.t == T_OBJ) {
    Value name, msg, st;
    Str* s;
    if (get(e, a_name, name) && name.t == T_STR) r.exc_type = utf16_to_utf8(as_str(name)->s);
    else if (!has_exc && name.is_undefined() && get(e, intern_ascii("constructor"), name) && name.t == T_OBJ && name.p != object_ctor_of(*this) && get(name, a_name, name) && name.t == T_STR)
      r.exc_type = utf16_to_utf8(as_str(name)->s);
    if (get(e, a_message, msg) && !msg.is_undefined() && to_str(msg, s)) r.message = utf16_to_utf8(s->s);
    else if (!has_exc && as_obj(e)->cls != C_ERROR) r.message = inspect(e, 1);
    if (get(e, a_stack, st) && st.t == T_STR) {
      std::string full = utf16_to_utf8(as_str(st)->s);
      std::size_t at = full.find("\n    at ");
      if (at != std::string::npos) r.stack = full.substr(at + 1);
    }
  } else {
    r.message = inspect(e, 0);
  }
  has_exc = false;  // an error raised while describing the error is dropped: E is what is reported
  S.unpin(pin);
  return r;
}

// ---- the value API ----

void HostClass::trace(State&, void*) {}
void HostClass::finalize(void*) {}

Ref::Ref(State& S, Value v) : S_(&S), slot_(S.pin(v)) {}
Ref::Ref(const Ref& r) : S_(r.S_), slot_(r.S_ ? r.S_->pin(r.get()) : -1) {}
Ref& Ref::operator=(const Ref& r) {
  if (this == &r) return *this;
  if (S_) S_->unpin(slot_);
  S_ = r.S_;
  slot_ = S_ ? S_->pin(r.get()) : -1;
  return *this;
}
Ref::~Ref() {
  if (S_) S_->unpin(slot_);
}
Value Ref::get() const { return S_ ? S_->pinned(slot_) : Value(); }
void Ref::set(Value v) {
  if (S_) S_->set_pinned(slot_, v);
}

int State::pin(Value v) {
  if (!I->free_pins.empty()) {
    int s = I->free_pins.back();
    I->free_pins.pop_back();
    I->pins[s] = v;
    return s;
  }
  I->pins.push_back(v);
  return static_cast<int>(I->pins.size()) - 1;
}
void State::unpin(int slot) {
  I->pins[slot] = Value();
  I->free_pins.push_back(slot);
}
Value State::pinned(int slot) { return I->pins[slot]; }
void State::set_pinned(int slot, Value v) { I->pins[slot] = v; }

void State::collect() { I->collect(); }

Value State::str(std::string_view utf8) { return sv(I->new_str_utf8(utf8)); }
Value State::object() { return ov(I->new_object()); }
Value State::array(const std::vector<Value>& items) {
  Array* a = I->new_array();
  a->elems.assign(items.begin(), items.end());
  return ov(a);
}
Value State::native(std::string_view name, NativeFn fn, void* data, int length) {
  Function* f = I->new_native(std::string(name).c_str(), fn, length, data);
  f->ctor = true;  // a host's native may be a constructor: it sees CallArgs::new_target
  return ov(f);
}
Value State::host_object(HostClass* cls, void* data, Value proto) {
  HostObj* h = new HostObj;
  h->cls = C_HOST;
  h->proto = proto.t == T_OBJ ? as_obj(proto) : I->object_proto;
  h->hcls = cls;
  h->data = data;
  I->link(h, G_OBJ);
  return ov(h);
}
void* State::host_data(Value v) { return v.t == T_OBJ && as_obj(v)->cls == C_HOST ? static_cast<HostObj*>(as_obj(v))->data : nullptr; }
HostClass* State::host_class(Value v) {
  return v.t == T_OBJ && as_obj(v)->cls == C_HOST ? static_cast<HostObj*>(as_obj(v))->hcls : nullptr;
}
Value State::global() { return ov(I->global); }

Kind State::kind(Value v) {
  switch (v.t) {
    case T_NULL: return Kind::Null;
    case T_BOOL: return Kind::Bool;
    case T_NUM: return Kind::Number;
    case T_STR: return Kind::String;
    case T_SYM: return Kind::Symbol;
    case T_OBJ: return as_obj(v)->cls == C_ARRAY ? Kind::Array : as_obj(v)->cls == C_FUNCTION ? Kind::Function : Kind::Object;
    default: return Kind::Undefined;
  }
}
std::string State::str_utf8(Value v) { return v.t == T_STR ? utf16_to_utf8(as_str(v)->s) : std::string(); }
std::size_t State::length(Value v) {
  if (v.t == T_STR) return as_str(v)->s.size();
  if (I->is_array(v)) return static_cast<Array*>(as_obj(v))->elems.size();
  return 0;
}
bool State::truthy(Value v) { return I->truthy(v); }
bool State::strict_equal(Value a, Value b) { return I->strict_equals(a, b); }
bool State::plain_object(Value v) {
  if (v.t != T_OBJ || as_obj(v)->cls != C_OBJECT) return false;
  const Object* proto = as_obj(v)->proto;
  return !proto || !proto->proto;
}

bool State::get(Value obj, std::string_view name, Value* out) {
  return I->get_prop(obj, I->key_of(I->new_str_utf8(name)), *out) >= 0;
}
bool State::set(Value obj, std::string_view name, Value v) { return I->put_prop(obj, I->key_of(I->new_str_utf8(name)), v) >= 0; }
bool State::define(Value obj, std::string_view name, Value v, bool enumerable) {
  if (obj.t != T_OBJ) return I->throw_type("Cannot define a property on a value that is not an object");
  return I->define_own(as_obj(obj), I->key_of(I->new_str_utf8(name)), v, P_WRITABLE | P_CONFIG | (enumerable ? P_ENUM : 0));
}
bool State::to_string(Value v, std::string* out) {
  Str* s;
  if (!I->to_str(v, s)) return false;
  *out = utf16_to_utf8(s->s);
  return true;
}
bool State::to_number(Value v, double* out) { return I->to_number(v, *out); }
std::vector<std::string> State::keys(Value obj) {
  std::vector<std::string> r;
  if (obj.t != T_OBJ) return r;
  Values ks;
  if (!I->own_keys(as_obj(obj), ks, true, true, false)) return r;
  for (Value k : ks) r.push_back(utf16_to_utf8(as_str(k)->s));
  return r;
}
Result State::take_error() { return I->error_result(); }

Value State::get_global(std::string_view name) { return I->get_data(I->global, I->intern(utf8_to_utf16(name))); }
void State::set_global(std::string_view name, Value v) { I->set_data(I->global, I->intern(utf8_to_utf16(name)), v, P_WRITABLE | P_CONFIG); }

NRes State::error(std::string_view type, std::string_view msg) {
  I->throw_error(std::string(type).c_str(), "%s", std::string(msg).c_str());
  return NRes::err();
}
NRes State::raise(Value v) {
  I->throw_value(v);
  return NRes::err();
}

}  // namespace js
}  // namespace nfcast
