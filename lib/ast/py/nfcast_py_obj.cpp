// nfcast-py: heap objects, the collector, hashing and equality, repr/str, number formatting and parsing.
#include <cinttypes>
#include <cmath>
#include <cstdarg>
#include <cstdlib>
#include <functional>

#include "nfcast_py_impl.hpp"

namespace nfcast {
namespace py {

// ---- UTF-8 ---------------------------------------------------------------------------------------------------------------
std::int64_t utf8_len(std::string_view s) {
  std::int64_t n = 0;
  for (unsigned char c : s)
    if ((c & 0xC0) != 0x80) n++;
  return n;
}
std::size_t utf8_offset(std::string_view s, std::int64_t i) {
  std::size_t p = 0;
  while (p < s.size() && i > 0) {
    p++;
    while (p < s.size() && (static_cast<unsigned char>(s[p]) & 0xC0) == 0x80) p++;
    i--;
  }
  return p;
}
void utf8_put(std::string& out, std::uint32_t cp) {
  if (cp < 0x80) {
    out += static_cast<char>(cp);
  } else if (cp < 0x800) {
    out += static_cast<char>(0xC0 | (cp >> 6));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  } else if (cp < 0x10000) {
    out += static_cast<char>(0xE0 | (cp >> 12));
    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  } else {
    out += static_cast<char>(0xF0 | (cp >> 18));
    out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  }
}
std::uint32_t utf8_get(std::string_view s, std::size_t& p) {
  unsigned char c = s[p++];
  if (c < 0x80) return c;
  int n = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
  std::uint32_t cp = c & (0x3F >> n);
  for (int k = 0; k < n && p < s.size(); k++) cp = (cp << 6) | (static_cast<unsigned char>(s[p++]) & 0x3F);
  return cp;
}

std::uint32_t hash_bytes(std::string_view s) {
  std::uint32_t h = 2166136261u;
  for (unsigned char c : s) {
    h ^= c;
    h *= 16777619u;
  }
  return h;
}

// ---- numbers ------------------------------------------------------------------------------------------------------------
// 0 ok, 1 invalid, 2 out of the 64-bit range
static int parse_int(std::string_view s, int base, std::int64_t& out) {
  std::size_t b = 0, e = s.size();
  while (b < e && isspace(static_cast<unsigned char>(s[b]))) b++;
  while (e > b && isspace(static_cast<unsigned char>(s[e - 1]))) e--;
  if (b == e) return 1;
  bool neg = false;
  if (s[b] == '+' || s[b] == '-') {
    neg = s[b] == '-';
    b++;
  }
  if (b + 1 < e && s[b] == '0') {
    char x = s[b + 1] | 32;
    int pb = x == 'x' ? 16 : x == 'o' ? 8 : x == 'b' ? 2 : 0;
    if (pb && (base == 0 || base == pb)) {
      base = pb;
      b += 2;
      if (b < e && s[b] == '_') b++;
    }
  }
  if (base == 0) {
    base = 10;
    if (e - b > 1 && s[b] == '0') {
      for (std::size_t k = b; k < e; k++)
        if (s[k] != '0' && s[k] != '_') return 1;
    }
  }
  if (b == e) return 1;
  std::uint64_t v = 0;
  bool over = false, prev_us = true;
  for (std::size_t k = b; k < e; k++) {
    char c = s[k];
    if (c == '_') {
      if (prev_us) return 1;
      prev_us = true;
      continue;
    }
    prev_us = false;
    int d = c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'z' ? (c | 32) - 'a' + 10 : 99;
    if (d >= base) return 1;
    if (v > (UINT64_MAX - d) / base) over = true;
    v = v * base + d;
  }
  if (prev_us) return 1;
  if (over || v > static_cast<std::uint64_t>(INT64_MAX) + (neg ? 1 : 0)) return 2;
  out = neg ? static_cast<std::int64_t>(0 - v) : static_cast<std::int64_t>(v);
  return 0;
}
bool str_to_int(std::string_view s, int base, std::int64_t& out) { return parse_int(s, base, out) == 0; }
int str_to_int_code(std::string_view s, int base, std::int64_t& out) { return parse_int(s, base, out); }

bool str_to_float(std::string_view s, double& out) {
  std::string t;
  std::size_t b = 0, e = s.size();
  while (b < e && isspace(static_cast<unsigned char>(s[b]))) b++;
  while (e > b && isspace(static_cast<unsigned char>(s[e - 1]))) e--;
  for (std::size_t k = b; k < e; k++) {
    if (s[k] == '_') {
      if (k == b || k + 1 == e || !isdigit(static_cast<unsigned char>(s[k - 1])) || !isdigit(static_cast<unsigned char>(s[k + 1]))) return false;
      continue;
    }
    t += s[k];
  }
  if (t.empty()) return false;
  std::string low;
  for (char c : t) low += static_cast<char>(tolower(static_cast<unsigned char>(c)));
  std::string body = low;
  bool neg = false;
  if (!body.empty() && (body[0] == '+' || body[0] == '-')) {
    neg = body[0] == '-';
    body = body.substr(1);
  }
  if (body == "inf" || body == "infinity") {
    out = neg ? -HUGE_VAL : HUGE_VAL;
    return true;
  }
  if (body == "nan") {
    out = NAN;
    return true;
  }
  for (char c : body)
    if (!(isdigit(static_cast<unsigned char>(c)) || c == '.' || c == 'e' || c == '+' || c == '-')) return false;
  char* end = nullptr;
  out = strtod(t.c_str(), &end);
  return end && *end == 0;
}

std::string float_repr(double d) {
  if (std::isnan(d)) return "nan";
  if (std::isinf(d)) return d > 0 ? "inf" : "-inf";
  if (d == 0) return std::signbit(d) ? "-0.0" : "0.0";
  char buf[64];
  int prec = 1;
  for (; prec <= 17; prec++) {
    snprintf(buf, sizeof buf, "%.*e", prec - 1, d);
    if (strtod(buf, nullptr) == d) break;
  }
  // buf: [-]D.DDDDe[+-]XX
  std::string s = buf;
  bool neg = s[0] == '-';
  if (neg) s = s.substr(1);
  std::size_t epos = s.find('e');
  int ex = atoi(s.c_str() + epos + 1);
  std::string digits;
  for (std::size_t k = 0; k < epos; k++)
    if (s[k] != '.') digits += s[k];
  while (digits.size() > 1 && digits.back() == '0') digits.pop_back();
  std::string out;
  if (ex >= -4 && ex < 16) {
    if (ex >= 0) {
      std::string ip = digits.substr(0, std::min<std::size_t>(digits.size(), ex + 1));
      while (static_cast<int>(ip.size()) < ex + 1) ip += '0';
      std::string fp = static_cast<int>(digits.size()) > ex + 1 ? digits.substr(ex + 1) : "0";
      out = ip + "." + fp;
    } else {
      out = "0." + std::string(-ex - 1, '0') + digits;
    }
  } else {
    out = digits.substr(0, 1);
    if (digits.size() > 1) out += "." + digits.substr(1);
    char eb[16];
    snprintf(eb, sizeof eb, "e%c%02d", ex < 0 ? '-' : '+', ex < 0 ? -ex : ex);
    out += eb;
  }
  return neg ? "-" + out : out;
}

// ---- allocation -----------------------------------------------------------------------------------------------------------
Str* StateImpl::new_str(std::string_view s) {
  Str* o = alloc<Str>(K_STR);
  o->s.assign(s.data(), s.size());
  o->hashed = false;
  o->interned = false;
  o->hash = 0;
  o->ncp = -1;
  return o;
}
Str* StateImpl::intern(std::string_view s) {
  auto it = interned.find(s);
  if (it != interned.end()) return it->second;
  Str* o = new_str(s);
  o->interned = true;
  interned.emplace(std::string_view(o->s), o);
  return o;
}
List* StateImpl::new_list() { return alloc<List>(K_LIST); }
Tuple* StateImpl::new_tuple() { return alloc<Tuple>(K_TUPLE); }
Dict* StateImpl::new_dict(OKind k) { return alloc<Dict>(k); }
Value StateImpl::mk_tuple(std::initializer_list<Value> xs) {
  Tuple* t = new_tuple();
  t->v.assign(xs.begin(), xs.end());
  return vobj(t);
}
Type* StateImpl::new_type(std::string_view name, Type* base, bool builtin) {
  Type* t = alloc<Type>(K_TYPE);
  t->name = intern(name);
  t->base = base;
  t->dict = new_dict();
  t->is_exc = base && base->is_exc;
  t->builtin = builtin;
  return t;
}
Inst* StateImpl::new_inst(Type* t) {
  Inst* o = alloc<Inst>(K_INST);
  o->type = t;
  o->dict = nullptr;
  o->args = vobj(new_tuple());
  o->cause = Value::null();
  o->context = Value::null();
  o->suppress_context = false;
  return o;
}
Native* StateImpl::new_native(std::string_view name, NativeFn fn, void* data) {
  Native* n = alloc<Native>(K_NATIVE);
  n->fn = fn;
  n->data = data;
  n->name = intern(name);
  return n;
}

std::int64_t StateImpl::str_len(Str* s) {
  if (s->ncp < 0) s->ncp = static_cast<std::int32_t>(utf8_len(s->s));
  return s->ncp;
}

std::int64_t Range::len() const {
  if (step > 0) return start < stop ? (stop - start + step - 1) / step : 0;
  return start > stop ? (start - stop - step - 1) / (-step) : 0;
}

int Frame::line() const {
  int p = pc > 0 ? pc - 1 : 0;
  return p < static_cast<int>(code->lines.size()) ? code->lines[p] : code->firstline;
}

// ---- the collector --------------------------------------------------------------------------------------------------------
void StateImpl::mark(Value v) {
  if (v.t == T_OBJ && v.o) mark_obj(v.o);
}
void StateImpl::mark_obj(Obj* o) {
  if (!o || o->marked) return;
  o->marked = 1;
  gray.push_back(o);
}

static void trace(StateImpl* I, Obj* o) {
  auto m = [I](Value v) { I->mark(v); };
  auto mo = [I](Obj* x) { I->mark_obj(x); };
  switch (o->kind) {
    case K_STR:
    case K_RANGE:
    case K_BIG:  // no heap children
      break;
    case K_LIST:
      for (Value& v : static_cast<List*>(o)->v) m(v);
      break;
    case K_TUPLE:
      for (Value& v : static_cast<Tuple*>(o)->v) m(v);
      break;
    case K_DICT:
    case K_SET:
      for (DEntry& e : static_cast<Dict*>(o)->e) {
        m(e.k);
        m(e.v);
      }
      break;
    case K_FUNC: {
      Func* f = static_cast<Func*>(o);
      mo(f->code);
      mo(f->globals);
      for (Value& v : f->defaults) m(v);
      mo(f->kwdefaults);
      for (Cell* c : f->closure) mo(c);
      mo(f->name);
      mo(f->qualname);
      mo(f->attrs);
      break;
    }
    case K_NATIVE:
      mo(static_cast<Native*>(o)->name);
      break;
    case K_BOUND:
      m(static_cast<Bound*>(o)->self);
      m(static_cast<Bound*>(o)->fn);
      break;
    case K_GEN:
      mo(static_cast<Gen*>(o)->frame);
      mo(static_cast<Gen*>(o)->name);
      break;
    case K_FRAME: {
      Frame* f = static_cast<Frame*>(o);
      mo(f->code);
      mo(f->func);
      mo(f->globals);
      mo(f->locals);
      for (int k = 0; k < f->sp; k++) m(f->r[k]);
      for (Cell* c : f->cells) mo(c);
      mo(f->back);
      mo(f->gen);
      m(f->ret_aux);
      m(f->handled);
      m(f->send_exc);
      break;
    }
    case K_CODE: {
      Code* c = static_cast<Code*>(o);
      for (Value& v : c->consts) m(v);
      for (Str* s : c->names) mo(s);
      for (Str* s : c->varnames) mo(s);
      for (Str* s : c->cellvars) mo(s);
      for (Str* s : c->freevars) mo(s);
      mo(c->name);
      mo(c->qualname);
      mo(c->filename);
      break;
    }
    case K_CELL:
      m(static_cast<Cell*>(o)->v);
      break;
    case K_TYPE: {
      Type* t = static_cast<Type*>(o);
      mo(t->name);
      mo(t->base);
      mo(t->dict);
      break;
    }
    case K_INST: {
      Inst* x = static_cast<Inst*>(o);
      mo(x->type);
      mo(x->dict);
      m(x->args);
      m(x->cause);
      m(x->context);
      for (TbEntry& t : x->tb) {
        mo(t.code);
        mo(t.frame);
      }
      break;
    }
    case K_ITER: {
      Iter* it = static_cast<Iter*>(o);
      m(it->src);
      for (Value& v : it->subs) m(v);
      break;
    }
    case K_SLICE: {
      Slice* s = static_cast<Slice*>(o);
      m(s->lo);
      m(s->hi);
      m(s->step);
      break;
    }
    case K_HOST: {
      Host* h = static_cast<Host*>(o);
      if (h->cls) h->cls->trace(*I->S, h->data);
      break;
    }
    case K_TASK:
      mo(static_cast<Task*>(o)->top);
      m(static_cast<Task*>(o)->result);
      m(static_cast<Task*>(o)->susp_aux);
      break;
    case K_VIEW:
      mo(static_cast<View*>(o)->d);
      break;
    case K_WRAP:
      m(static_cast<Wrap*>(o)->fn);
      m(static_cast<Wrap*>(o)->setter);
      break;
    case K_SUPER:
      mo(static_cast<Super*>(o)->start);
      m(static_cast<Super*>(o)->self);
      break;
  }
}

void StateImpl::free_obj(Obj* o) {
  switch (o->kind) {
    case K_STR: delete static_cast<Str*>(o); break;
    case K_LIST: delete static_cast<List*>(o); break;
    case K_TUPLE: delete static_cast<Tuple*>(o); break;
    case K_DICT:
    case K_SET: delete static_cast<Dict*>(o); break;
    case K_FUNC: delete static_cast<Func*>(o); break;
    case K_NATIVE: delete static_cast<Native*>(o); break;
    case K_BOUND: delete static_cast<Bound*>(o); break;
    case K_GEN: delete static_cast<Gen*>(o); break;
    case K_FRAME: delete static_cast<Frame*>(o); break;
    case K_CODE: delete static_cast<Code*>(o); break;
    case K_CELL: delete static_cast<Cell*>(o); break;
    case K_TYPE: delete static_cast<Type*>(o); break;
    case K_INST: delete static_cast<Inst*>(o); break;
    case K_RANGE: delete static_cast<Range*>(o); break;
    case K_ITER: delete static_cast<Iter*>(o); break;
    case K_SLICE: delete static_cast<Slice*>(o); break;
    case K_HOST: {
      Host* h = static_cast<Host*>(o);
      if (h->cls) h->cls->finalize(h->data);
      delete h;
      break;
    }
    case K_TASK: delete static_cast<Task*>(o); break;
    case K_VIEW: delete static_cast<View*>(o); break;
    case K_BIG: delete static_cast<Big*>(o); break;
    case K_WRAP: delete static_cast<Wrap*>(o); break;
    case K_SUPER: delete static_cast<Super*>(o); break;
  }
}

// A width or precision digit, saturating far below INT_MAX (the padding it asks for is then refused by reserve).
static int add_digit(int x, char c) { return x >= 100000000 ? x : x * 10 + (c - '0'); }

// ---- heap size and the limit ----------------------------------------------------------------------------------------------
template <class V>
static std::size_t cap_bytes(const V& v) {
  return v.capacity() * sizeof(typename V::value_type);
}
// A string's buffer outside the object only past the small-string capacity; counted whole, an estimate either way.
static std::size_t str_bytes(const std::string& s) { return s.capacity() > 15 ? s.capacity() + 1 : 0; }

std::size_t StateImpl::obj_size(Obj* o) {
  switch (o->kind) {
    case K_STR: return sizeof(Str) + str_bytes(static_cast<Str*>(o)->s);
    case K_LIST: return sizeof(List) + cap_bytes(static_cast<List*>(o)->v);
    case K_TUPLE: return sizeof(Tuple) + cap_bytes(static_cast<Tuple*>(o)->v);
    case K_DICT:
    case K_SET: {
      Dict* d = static_cast<Dict*>(o);
      return sizeof(Dict) + cap_bytes(d->e) + cap_bytes(d->idx);
    }
    case K_FUNC: {
      Func* fn = static_cast<Func*>(o);
      return sizeof(Func) + cap_bytes(fn->defaults) + cap_bytes(fn->closure);
    }
    case K_NATIVE: return sizeof(Native);
    case K_BOUND: return sizeof(Bound);
    case K_GEN: return sizeof(Gen);
    case K_FRAME: {
      Frame* fr = static_cast<Frame*>(o);
      return sizeof(Frame) + cap_bytes(fr->r) + cap_bytes(fr->cells);
    }
    case K_CODE: {
      Code* c = static_cast<Code*>(o);
      return sizeof(Code) + cap_bytes(c->code) + cap_bytes(c->lines) + cap_bytes(c->consts) + cap_bytes(c->counts) +
             cap_bytes(c->names) +
             cap_bytes(c->varnames) + cap_bytes(c->cellvars) + cap_bytes(c->freevars) + cap_bytes(c->cell2arg) + cap_bytes(c->excs);
    }
    case K_CELL: return sizeof(Cell);
    case K_TYPE: return sizeof(Type);
    case K_INST: return sizeof(Inst) + cap_bytes(static_cast<Inst*>(o)->tb);
    case K_RANGE: return sizeof(Range);
    case K_ITER: return sizeof(Iter) + cap_bytes(static_cast<Iter*>(o)->subs);
    case K_SLICE: return sizeof(Slice);
    case K_HOST: return sizeof(Host);
    case K_TASK: return sizeof(Task);
    case K_VIEW: return sizeof(View);
    case K_BIG: return sizeof(Big) + cap_bytes(static_cast<Big*>(o)->limbs);
    case K_WRAP: return sizeof(Wrap);
    case K_SUPER: return sizeof(Super);
  }
  return sizeof(Obj);
}

void StateImpl::measure_young() {
  for (Obj* o = heap; o != measured; o = o->gcnext) bytes += obj_size(o);
  measured = heap;
  S->stats.heap_bytes = bytes;
  if (bytes > gc_bytes) gc_wanted = true;
}

bool StateImpl::reserve(std::uint64_t n) {
  // Far past any heap: refused even without a limit, so a size computation cannot wrap a 32-bit size_t.
  const std::uint64_t kMax = static_cast<std::uint64_t>(SIZE_MAX / 4);
  std::size_t lim = S->heap_limit ? mem_ceiling() : 0;
  std::size_t floor = live_bytes < bytes ? live_bytes : bytes;
  if (n > kMax || (lim && (floor > lim || n > lim - floor))) {
    out_of_memory();
    return false;
  }
  // It fits once the garbage is gone: the next safe point collects, and raises if it still does not fit.
  if (lim && n > lim - (bytes < lim ? bytes : lim)) interrupt = gc_wanted = true;
  return true;
}

void StateImpl::out_of_memory() {
  S->stats.memory_errors++;
  // The handler needs room: the exception's traceback keeps the frames that hold the memory alive while it runs.
  std::size_t lim = S->heap_limit;
  if (lim) {
    mem_room = lim / 8 > 64 * 1024 ? lim / 8 : 64 * 1024;
    mem_grace = (bytes > lim ? bytes : lim) + mem_room;
  }
  // The garbage the failed work left is collected at the next safe point; the grace ends there if it was enough.
  interrupt = gc_wanted = true;
  raise(e_memory, "");
}

void StateImpl::collect(bool finalize, bool minor) {
  // Inline caches (Instr::cached) hold values, but they are not roots: a LOAD_GLOBAL cache must not keep a value
  // alive after the dict that held it drops it (that would defeat finalization of dropped generators). Clear every
  // cache before marking, so a cache is only ever used between two collections, while its versions still guard it.
  for (Obj* o = heap; o; o = o->gcnext)
    if (o->kind == K_CODE)
      for (Instr& in : static_cast<Code*>(o)->code) {
        in.cache_ok = false;
        in.cached = Value();
        in.cache_key = nullptr;
        in.cached_bound = Value();
        in.bound_self = nullptr;
      }
  if (minor) S->stats.minor_collections++;
  else S->stats.collections++;
  auto drain = [this]() {
    while (!gray.empty()) {
      Obj* o = gray.back();
      gray.pop_back();
      trace(this, o);
    }
  };
  mark_obj(globals);
  mark_obj(builtins);
  mark_obj(modules);
  mark_obj(prelude);
  mark_obj(tramp_call);
  mark_obj(tramp_fin);
  mark(notimpl);
  for (Type* t : all_types) mark_obj(t);
  for (auto& kv : interned) mark_obj(kv.second);
  for (Value& v : pins) mark(v);
  for (Task* t : tasks) mark_obj(t);
  for (Gen* g : close_queue) mark_obj(g);
  mark(exc);
  mark(req_fn);
  for (Value& v : req_args) mark(v);
  for (Value& v : req_kwn) mark(v);
  for (Value& v : req_kwv) mark(v);
  mark_obj(req_gen);
  mark(req_val);
  mark(req_aux);
  drain();
  // Suspended generators with a handler at their pause point that nothing reaches are closed, as CPython closes them
  // when the last reference goes. One that another such generator reaches is left to it (yield from closes it, or it is
  // dropped when its owner's frame goes), so owners close first, as reference counting would order them.
  std::vector<Gen*> keep, cand;
  for (Gen* g : fin_gens) {
    if (g->st != G_SUSPENDED) {
      g->listed = false;
      continue;
    }
    if (g->marked || !finalize)
      keep.push_back(g);
    else
      cand.push_back(g);
  }
  for (Gen* g : cand) g->frame->gen = nullptr;  // a frame's link to its own generator is not ownership
  for (Gen* g : cand) {
    mark_obj(g->frame);
    drain();
  }
  for (Gen* g : cand) g->frame->gen = g;
  for (Gen* g : cand) {
    if (g->marked) {
      keep.push_back(g);  // owned by another candidate (or by itself, a cycle: not closed)
    } else {
      g->listed = false;
      close_queue.push_back(g);
    }
  }
  if (minor) {
    // A minor collection never finalizes: mark every listed generator (and its frame through the frame
    // trace) so the young sweep cannot free one awaiting its close, then sweep only the young prefix.
    for (Gen* g : fin_gens) mark_obj(g);
    drain();
    Obj** pp = &heap;
    std::size_t kept = 0, freed = 0;
    while (*pp && *pp != young_limit) {
      Obj* o = *pp;
      if (o->marked) {
        o->marked = 0;
        pp = &o->gcnext;
        kept++;
      } else {
        *pp = o->gcnext;
        bytes -= obj_size(o);
        free_obj(o);
        S->stats.frees++;
        freed++;
      }
    }
    for (Obj* o = *pp; o; o = o->gcnext) o->marked = 0;  // old segment: clear marks, free nothing
    nobj -= freed;
    // Restart the count from zero: counting survivors would re-trigger a minor on the next allocation
    // whenever most young objects survive (deep recursion), tracing every root O(n^2) times.
    (void)kept;
    young_count = 0;
    minor_wanted = false;
    measured = heap;
    interrupt = gc_wanted || drop_wanted || !close_queue.empty();
    return;
  }
  for (Gen* g : keep) mark_obj(g);
  for (Gen* g : close_queue) mark_obj(g);
  drain();
  fin_gens.swap(keep);
  Obj** pp = &heap;
  std::size_t live = 0;
  live_bytes = 0;
  while (*pp) {
    Obj* o = *pp;
    if (o->marked) {
      o->marked = 0;
      pp = &o->gcnext;
      live++;
      live_bytes += obj_size(o);
    } else {
      *pp = o->gcnext;
      free_obj(o);
      S->stats.frees++;
    }
  }
  nobj = live;
  threshold = live * 2 > 4096 ? live * 2 : 4096;
  bytes = live_bytes;
  measured = heap;
  S->stats.heap_bytes = bytes;
  // a reserve refusal leaves the heap just under the limit: the grace must outlast that
  if (mem_grace && bytes + mem_room / 2 <= S->heap_limit) mem_grace = 0;
  gc_bytes = bytes * 2 > kGcMinBytes ? bytes * 2 : kGcMinBytes;
  if (S->heap_limit && gc_bytes > mem_ceiling()) gc_bytes = mem_ceiling();
  gc_wanted = false;
  young_limit = heap;
  young_count = 0;
  minor_wanted = false;
  interrupt = !close_queue.empty() || drop_wanted;
}

// ---- types --------------------------------------------------------------------------------------------------------------
Type* StateImpl::type_of(Value v) {
  switch (v.t) {
    case T_NULL:
    case T_NONE: return t_none;
    case T_BOOL: return t_bool;
    case T_INT: return t_int;
    case T_FLOAT: return t_float;
    case T_OBJ: break;
  }
  switch (v.o->kind) {
    case K_STR: return t_str;
    case K_LIST: return t_list;
    case K_TUPLE: return t_tuple;
    case K_DICT: return t_dict;
    case K_SET: return t_set;
    case K_FUNC: return t_function;
    case K_NATIVE: return t_builtin;
    case K_BOUND: return t_method;
    case K_GEN: return t_generator;
    case K_FRAME: return t_frame;
    case K_CODE: return t_code;
    case K_CELL: return t_cell;
    case K_TYPE: return t_type;
    case K_INST: return static_cast<Inst*>(v.o)->type;
    case K_RANGE: return t_range;
    case K_ITER: return t_iter;
    case K_SLICE: return t_slice;
    case K_HOST: return t_host;
    case K_TASK: return t_object;
    case K_VIEW: return t_view;
    case K_BIG: return t_int;
    case K_WRAP: {
      WrapKind w = static_cast<Wrap*>(v.o)->wk;
      return w == W_STATIC ? t_staticmethod : w == W_CLASS ? t_classmethod : t_property;
    }
    case K_SUPER: return t_super;
  }
  return t_object;
}
bool StateImpl::is_subtype(Type* a, Type* b) {
  for (; a; a = a->base)
    if (a == b) return true;
  return false;
}
const char* StateImpl::tname(Value v) {
  if (is_kind(v, K_HOST)) return static_cast<Host*>(v.o)->cls->name;
  if (is_kind(v, K_VIEW)) {
    IterKind k = static_cast<View*>(v.o)->ik;
    return k == I_DICT_K ? "dict_keys" : k == I_DICT_V ? "dict_values" : "dict_items";
  }
  return type_of(v)->name->s.c_str();
}
Value StateImpl::lookup_type(Type* t, Str* name) {
  for (; t; t = t->base) {
    Value v = dict_get_str(t->dict, name);
    if (!v.is_null()) return v;
  }
  return Value::null();
}

// ---- errors ---------------------------------------------------------------------------------------------------------------
Value StateImpl::new_exc(Type* t, std::string_view msg) {
  Inst* e = new_inst(t);
  Tuple* a = static_cast<Tuple*>(e->args.o);
  a->v.push_back(vobj(new_str(msg)));
  return vobj(e);
}
NRes StateImpl::raise(Type* t, std::string_view msg) {
  exc = new_exc(t, msg);
  return NRes::err();
}
NRes StateImpl::raise_fmt(Type* t, const char* fmt, ...) {
  char buf[512];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  return raise(t, buf);
}
NRes StateImpl::raise_value(Value v) {
  if (is_kind(v, K_TYPE) && static_cast<Type*>(v.o)->is_exc) {
    exc = vobj(new_inst(static_cast<Type*>(v.o)));
    return NRes::err();
  }
  if (is_kind(v, K_INST) && static_cast<Inst*>(v.o)->type->is_exc) {
    exc = v;
    return NRes::err();
  }
  return raise(e_type, "exceptions must derive from BaseException");
}
Type* StateImpl::exc_type_named(std::string_view name) {
  Value v = dict_get_str(builtins, intern(name));
  if (is_kind(v, K_TYPE) && static_cast<Type*>(v.o)->is_exc) return static_cast<Type*>(v.o);
  if (globals) {
    v = dict_get_str(globals, intern(name));
    if (is_kind(v, K_TYPE) && static_cast<Type*>(v.o)->is_exc) return static_cast<Type*>(v.o);
  }
  return nullptr;
}

// ---- hashing and equality --------------------------------------------------------------------------------------------------
static std::uint32_t hash_int(std::int64_t i) {
  std::uint64_t u = static_cast<std::uint64_t>(i);
  u ^= u >> 33;
  u *= 0xff51afd7ed558ccdull;
  u ^= u >> 33;
  return static_cast<std::uint32_t>(u);
}

bool StateImpl::hash(Value v, std::uint32_t& h) {
  switch (v.t) {
    case T_NULL:
    case T_NONE: h = 0x9e3779b9u; return true;
    case T_BOOL:
    case T_INT: h = hash_int(v.i); return true;
    case T_FLOAT: {
      double d = v.d;
      if (d == std::floor(d) && d >= -9.2e18 && d <= 9.2e18) {
        h = hash_int(static_cast<std::int64_t>(d));
      } else {
        std::uint64_t b;
        memcpy(&b, &d, 8);
        h = hash_int(static_cast<std::int64_t>(b));
      }
      return true;
    }
    case T_OBJ: break;
  }
  switch (v.o->kind) {
    case K_BIG: h = static_cast<std::uint32_t>(big_hash(v)); return true;
    case K_STR: {
      Str* s = as_str(v);
      if (!s->hashed) {
        s->hash = hash_bytes(s->s);
        s->hashed = true;
      }
      h = s->hash;
      return true;
    }
    case K_TUPLE: {
      std::uint32_t acc = 0x345678u;
      for (Value& x : static_cast<Tuple*>(v.o)->v) {
        std::uint32_t hx;
        if (!hash(x, hx)) return false;
        acc = (acc ^ hx) * 1000003u;
      }
      h = acc;
      return true;
    }
    case K_LIST:
    case K_DICT:
    case K_SET:
      raise_fmt(e_type, "unhashable type: '%s'", tname(v));
      return false;
    default:
      h = hash_int(static_cast<std::int64_t>(reinterpret_cast<std::uintptr_t>(v.o) >> 3));
      return true;
  }
}

static bool num_eq(Value a, Value b) {
  if (a.t == T_FLOAT || b.t == T_FLOAT) {
    double x = a.t == T_FLOAT ? a.d : static_cast<double>(a.i);
    double y = b.t == T_FLOAT ? b.d : static_cast<double>(b.i);
    return x == y;
  }
  return a.i == b.i;
}

// Equality without user code (dict keys, `is`-like containers): instances compare by identity.
static bool raw_eq(Value a, Value b) {
  auto int_like = [](Value v) { return v.t == T_BOOL || v.t == T_INT || is_big(v); };
  if (int_like(a) && int_like(b)) return big_cmp(a, b) == 0;
  bool an = a.t == T_BOOL || a.t == T_INT || a.t == T_FLOAT, bn = b.t == T_BOOL || b.t == T_INT || b.t == T_FLOAT;
  if (an || bn) return an && bn && num_eq(a, b);
  if (a.t != b.t) return false;
  if (a.t != T_OBJ) return true;
  if (a.o == b.o) return true;
  if (a.o->kind != b.o->kind) return false;
  if (a.o->kind == K_STR) {
    Str* x = as_str(a);
    Str* y = as_str(b);
    if (x->interned && y->interned) return false;
    return x->s == y->s;
  }
  if (a.o->kind == K_TUPLE) {
    auto& x = static_cast<Tuple*>(a.o)->v;
    auto& y = static_cast<Tuple*>(b.o)->v;
    if (x.size() != y.size()) return false;
    for (std::size_t k = 0; k < x.size(); k++)
      if (!raw_eq(x[k], y[k])) return false;
    return true;
  }
  return false;
}

bool StateImpl::eq(Value a, Value b, bool& ok) {
  ok = true;
  auto int_like = [](Value v) { return v.t == T_BOOL || v.t == T_INT || is_big(v); };
  if (int_like(a) && int_like(b)) return big_cmp(a, b) == 0;
  bool an = a.t == T_BOOL || a.t == T_INT || a.t == T_FLOAT, bn = b.t == T_BOOL || b.t == T_INT || b.t == T_FLOAT;
  if (an || bn) return an && bn && num_eq(a, b);
  if (a.t != b.t) return false;
  if (a.t != T_OBJ) return true;
  if (a.o == b.o) return true;
  OKind ka = a.o->kind, kb = b.o->kind;
  if (ka == K_INST || kb == K_INST) {
    Value self = ka == K_INST ? a : b, other = ka == K_INST ? b : a;
    Value m = lookup_type(type_of(self), s_eq);
    if (!m.is_null() && m.t == T_OBJ && m.o->kind == K_FUNC) {
      Value r;
      if (!call_nested(m, {self, other}, r)) {
        ok = false;
        return false;
      }
      if (!(r.t == T_OBJ && notimpl.t == T_OBJ && r.o == notimpl.o)) {
        bool tok;
        bool t = truthy(r, tok);
        if (!tok) ok = false;
        return t;
      }
    }
    return false;
  }
  if (ka != kb) {
    if ((ka == K_DICT && kb == K_VIEW) || (ka == K_VIEW && kb == K_DICT)) return false;
    return false;
  }
  switch (ka) {
    case K_STR: return raw_eq(a, b);
    case K_LIST:
    case K_TUPLE: {
      auto& x = ka == K_LIST ? static_cast<List*>(a.o)->v : static_cast<Tuple*>(a.o)->v;
      auto& y = ka == K_LIST ? static_cast<List*>(b.o)->v : static_cast<Tuple*>(b.o)->v;
      if (x.size() != y.size()) return false;
      for (std::size_t k = 0; k < x.size() && k < y.size(); k++) {
        if (!eq(x[k], y[k], ok)) return false;
        if (!ok) return false;
      }
      return true;
    }
    case K_DICT: {
      Dict* x = static_cast<Dict*>(a.o);
      Dict* y = static_cast<Dict*>(b.o);
      if (x->used != y->used) return false;
      for (DEntry& e : x->e) {
        if (e.k.is_null()) continue;
        Value yv;
        if (!dict_get(y, e.k, yv, ok)) return false;
        if (!eq(e.v, yv, ok) || !ok) return false;
      }
      return true;
    }
    case K_SET: {
      Dict* x = static_cast<Dict*>(a.o);
      Dict* y = static_cast<Dict*>(b.o);
      if (x->used != y->used) return false;
      for (DEntry& e : x->e) {
        if (e.k.is_null()) continue;
        Value yv;
        if (!dict_get(y, e.k, yv, ok)) return false;
      }
      return true;
    }
    case K_RANGE: {
      Range* x = static_cast<Range*>(a.o);
      Range* y = static_cast<Range*>(b.o);
      std::int64_t lx = x->len(), ly = y->len();
      if (lx != ly) return false;
      if (lx == 0) return true;
      if (x->start != y->start) return false;
      return lx == 1 || x->step == y->step;
    }
    case K_BOUND: {
      Bound* x = static_cast<Bound*>(a.o);
      Bound* y = static_cast<Bound*>(b.o);
      return raw_eq(x->fn, y->fn) && x->self.t == y->self.t && (x->self.t != T_OBJ || x->self.o == y->self.o);
    }
    default: return false;
  }
}

bool StateImpl::truthy(Value v, bool& ok) {
  ok = true;
  switch (v.t) {
    case T_NULL:
    case T_NONE: return false;
    case T_BOOL:
    case T_INT: return v.i != 0;
    case T_FLOAT: return v.d != 0;
    case T_OBJ: break;
  }
  switch (v.o->kind) {
    case K_BIG: return !static_cast<Big*>(v.o)->limbs.empty();
    case K_STR: return !as_str(v)->s.empty();
    case K_LIST: return !static_cast<List*>(v.o)->v.empty();
    case K_TUPLE: return !static_cast<Tuple*>(v.o)->v.empty();
    case K_DICT:
    case K_SET: return static_cast<Dict*>(v.o)->used != 0;
    case K_RANGE: return static_cast<Range*>(v.o)->len() != 0;
    case K_VIEW: return static_cast<View*>(v.o)->d->used != 0;
    case K_INST: {
      Type* t = type_of(v);
      Value m = lookup_type(t, s_bool);
      bool is_len = false;
      if (m.is_null()) {
        m = lookup_type(t, s_len);
        is_len = true;
      }
      if (m.is_null() || !is_kind(m, K_FUNC)) return true;
      Value r;
      if (!call_nested(m, {v}, r)) {
        ok = false;
        return false;
      }
      if (is_len) return r.is_int() && r.i != 0;
      if (r.t != T_BOOL) {
        raise_fmt(e_type, "__bool__ should return bool, returned %s", tname(r));
        ok = false;
        return false;
      }
      return r.i != 0;
    }
    default: return true;
  }
}

// ---- dicts ----------------------------------------------------------------------------------------------------------------
void StateImpl::dict_rebuild(Dict* d, std::size_t cap) {
  std::vector<DEntry> ne;
  ne.reserve(d->used);
  for (DEntry& e : d->e)
    if (!e.k.is_null()) ne.push_back(e);
  d->e.swap(ne);
  std::size_t icap = d->idx.capacity();
  d->idx.assign(cap, -1);
  charge_growth(d->idx, icap);
  std::size_t mask = cap - 1;
  for (std::size_t k = 0; k < d->e.size(); k++) {
    std::size_t p = d->e[k].h & mask;
    while (d->idx[p] != -1) p = (p + 1) & mask;
    d->idx[p] = static_cast<std::int32_t>(k);
  }
}

long StateImpl::dict_find(Dict* d, Value k, std::uint32_t h, bool& ok) {
  ok = true;
  if (d->idx.empty()) return -1;
  std::size_t mask = d->idx.size() - 1;
  std::size_t p = h & mask;
  for (;;) {
    std::int32_t ix = d->idx[p];
    if (ix == -1) return -1;
    if (ix >= 0) {
      DEntry& e = d->e[ix];
      if (e.h == h && raw_eq(e.k, k)) return ix;
    }
    p = (p + 1) & mask;
  }
}

bool StateImpl::dict_get(Dict* d, Value k, Value& out, bool& ok) {
  std::uint32_t h;
  if (!hash(k, h)) {
    ok = false;
    return false;
  }
  long ix = dict_find(d, k, h, ok);
  if (ix < 0) return false;
  out = d->e[ix].v;
  return true;
}

Value StateImpl::dict_get_str(Dict* d, Str* k) {
  if (!k->hashed) {
    k->hash = hash_bytes(k->s);
    k->hashed = true;
  }
  if (d->idx.empty()) return Value::null();
  std::size_t mask = d->idx.size() - 1;
  std::size_t p = k->hash & mask;
  for (;;) {
    std::int32_t ix = d->idx[p];
    if (ix == -1) return Value::null();
    if (ix >= 0) {
      DEntry& e = d->e[ix];
      if (e.h == k->hash && e.k.t == T_OBJ && e.k.o->kind == K_STR && (e.k.o == k || as_str(e.k)->s == k->s)) return e.v;
    }
    p = (p + 1) & mask;
  }
}

bool StateImpl::dict_set(Dict* d, Value k, Value v) {
  std::uint32_t h;
  if (!hash(k, h)) return false;
  bool ok;
  long ix = dict_find(d, k, h, ok);
  if (ix >= 0) {
    d->e[ix].v = v;
    d->version++;
    return true;
  }
  if ((d->e.size() + 1) * 3 >= d->idx.size() * 2) {
    std::size_t cap = 8;
    while (cap * 2 <= (d->used + 1) * 3) cap <<= 1;
    dict_rebuild(d, cap);
  }
  std::size_t mask = d->idx.size() - 1;
  std::size_t p = h & mask;
  while (d->idx[p] >= 0) p = (p + 1) & mask;
  d->idx[p] = static_cast<std::int32_t>(d->e.size());
  std::size_t cap = d->e.capacity();
  d->e.push_back(DEntry{k, v, h});
  charge_growth(d->e, cap);
  d->used++;
  d->version++;
  return true;
}
void StateImpl::dict_set_str(Dict* d, Str* k, Value v) { dict_set(d, vobj(k), v); }

bool StateImpl::dict_del(Dict* d, Value k, bool& found) {
  found = false;
  std::uint32_t h;
  if (!hash(k, h)) return false;
  if (d->idx.empty()) return true;
  std::size_t mask = d->idx.size() - 1;
  std::size_t p = h & mask;
  for (;;) {
    std::int32_t ix = d->idx[p];
    if (ix == -1) return true;
    if (ix >= 0) {
      DEntry& e = d->e[ix];
      if (e.h == h && raw_eq(e.k, k)) {
        d->idx[p] = -2;
        e.k = Value::null();
        e.v = Value::null();
        d->used--;
        d->version++;
        found = true;
        if (d->used == 0) {
          d->e.clear();
          d->idx.assign(8, -1);
        }
        return true;
      }
    }
    p = (p + 1) & mask;
  }
}
void StateImpl::dict_clear(Dict* d) {
  d->e.clear();
  d->idx.clear();
  d->used = 0;
  d->version++;
}

bool StateImpl::contains(Value c, Value x, bool& ok) {
  ok = true;
  if (c.t != T_OBJ) {
    raise_fmt(e_type, "argument of type '%s' is not a container or iterable", tname(c));
    ok = false;
    return false;
  }
  switch (c.o->kind) {
    case K_STR:
      if (!is_kind(x, K_STR)) {
        raise_fmt(e_type, "'in <string>' requires string as left operand, not %s", tname(x));
        ok = false;
        return false;
      }
      return as_str(c)->s.find(as_str(x)->s) != std::string::npos;
    case K_LIST:
    case K_TUPLE: {
      auto& v = c.o->kind == K_LIST ? static_cast<List*>(c.o)->v : static_cast<Tuple*>(c.o)->v;
      for (std::size_t k = 0; k < v.size(); k++) {
        if (v[k].t == T_OBJ && x.t == T_OBJ && v[k].o == x.o) return true;
        bool r = eq(v[k], x, ok);
        if (!ok) return false;
        if (r) return true;
      }
      return false;
    }
    case K_DICT:
    case K_SET: {
      Value out;
      bool r = dict_get(static_cast<Dict*>(c.o), x, out, ok);
      return r;
    }
    case K_VIEW: {
      View* vw = static_cast<View*>(c.o);
      if (vw->ik == I_DICT_K) {
        Value out;
        return dict_get(vw->d, x, out, ok);
      }
      for (DEntry& e : vw->d->e) {
        if (e.k.is_null()) continue;
        Value item = vw->ik == I_DICT_V ? e.v : mk_tuple({e.k, e.v});
        bool r = eq(item, x, ok);
        if (!ok) return false;
        if (r) return true;
      }
      return false;
    }
    case K_RANGE: {
      Range* r = static_cast<Range*>(c.o);
      if (!x.is_int()) {
        if (x.t == T_FLOAT && x.d == std::floor(x.d)) x = Value::integer(static_cast<std::int64_t>(x.d));
        else return false;
      }
      std::int64_t i = x.i;
      if (r->step > 0 ? (i < r->start || i >= r->stop) : (i > r->start || i <= r->stop)) return false;
      return (i - r->start) % r->step == 0;
    }
    case K_INST: {
      bool found;
      Value out;
      if (!call_method_nested(c, s_contains, {x}, out, found)) {
        ok = false;
        return false;
      }
      if (found) {
        bool t = truthy(out, ok);
        return t;
      }
      // fall back to iteration through __iter__ is not supported in slice 1
      raise_fmt(e_type, "argument of type '%s' is not iterable", tname(c));
      ok = false;
      return false;
    }
    default:
      raise_fmt(e_type, "argument of type '%s' is not a container or iterable", tname(c));
      ok = false;
      return false;
  }
}

// ---- repr and str ---------------------------------------------------------------------------------------------------------
static void repr_str(std::string_view s, std::string& out, bool ascii = false) {
  bool sq = s.find('\'') != std::string_view::npos, dq = s.find('"') != std::string_view::npos;
  char q = sq && !dq ? '"' : '\'';
  out += q;
  for (std::size_t k = 0; k < s.size();) {
    if (ascii && static_cast<unsigned char>(s[k]) >= 0x80) {
      std::size_t e = k;
      std::uint32_t cp = utf8_get(s, e);
      char b[16];
      if (cp < 0x100) snprintf(b, sizeof b, "\\x%02x", cp);
      else if (cp < 0x10000) snprintf(b, sizeof b, "\\u%04x", cp);
      else snprintf(b, sizeof b, "\\U%08x", cp);
      out += b;
      k = e;
      continue;
    }
    unsigned char c = s[k];
    if (c == static_cast<unsigned char>(q) || c == '\\') {
      out += '\\';
      out += static_cast<char>(c);
    } else if (c == '\n') {
      out += "\\n";
    } else if (c == '\r') {
      out += "\\r";
    } else if (c == '\t') {
      out += "\\t";
    } else if (c < 0x20 || c == 0x7f) {
      char b[8];
      snprintf(b, sizeof b, "\\x%02x", c);
      out += b;
    } else {
      out += static_cast<char>(c);
    }
    k++;
  }
  out += q;
}

static char hexaddr_buf[32];
static const char* addr(const void* p) {
  snprintf(hexaddr_buf, sizeof hexaddr_buf, "0x%" PRIxPTR, reinterpret_cast<std::uintptr_t>(p));
  return hexaddr_buf;
}

struct ReprGuard {
  static std::vector<Obj*>& stack() {
    static std::vector<Obj*> s;
    return s;
  }
  bool busy;
  Obj* o;
  explicit ReprGuard(Obj* x) : o(x) {
    busy = false;
    for (Obj* y : stack())
      if (y == x) busy = true;
    if (!busy) stack().push_back(x);
  }
  ~ReprGuard() {
    if (!busy) stack().pop_back();
  }
};

bool StateImpl::repr(Value v, std::string& out) {
  char buf[64];
  switch (v.t) {
    case T_NULL: out += "<NULL>"; return true;
    case T_NONE: out += "None"; return true;
    case T_BOOL: out += v.i ? "True" : "False"; return true;
    case T_INT:
      snprintf(buf, sizeof buf, "%" PRId64, v.i);
      out += buf;
      return true;
    case T_FLOAT: out += float_repr(v.d); return true;
    case T_OBJ: break;
  }
  Obj* o = v.o;
  switch (o->kind) {
    case K_BIG: out += big_repr(v); return true;
    case K_STR: repr_str(as_str(v)->s, out); return true;
    case K_LIST:
    case K_TUPLE: {
      bool list = o->kind == K_LIST;
      ReprGuard g(o);
      if (g.busy) {
        out += list ? "[...]" : "(...)";
        return true;
      }
      auto& xs = list ? static_cast<List*>(o)->v : static_cast<Tuple*>(o)->v;
      out += list ? '[' : '(';
      for (std::size_t k = 0; k < xs.size(); k++) {
        if (k) out += ", ";
        if (!repr(xs[k], out)) return false;
      }
      if (!list && xs.size() == 1) out += ',';
      out += list ? ']' : ')';
      return true;
    }
    case K_DICT: {
      ReprGuard g(o);
      if (g.busy) {
        out += "{...}";
        return true;
      }
      out += '{';
      bool first = true;
      for (DEntry& e : static_cast<Dict*>(o)->e) {
        if (e.k.is_null()) continue;
        if (!first) out += ", ";
        first = false;
        if (!repr(e.k, out)) return false;
        out += ": ";
        if (!repr(e.v, out)) return false;
      }
      out += '}';
      return true;
    }
    case K_SET: {
      Dict* d = static_cast<Dict*>(o);
      if (d->used == 0) {
        out += "set()";
        return true;
      }
      out += '{';
      bool first = true;
      for (DEntry& e : d->e) {
        if (e.k.is_null()) continue;
        if (!first) out += ", ";
        first = false;
        if (!repr(e.k, out)) return false;
      }
      out += '}';
      return true;
    }
    case K_VIEW: {
      View* vw = static_cast<View*>(o);
      out += tname(v);
      out += "([";
      bool first = true;
      for (DEntry& e : vw->d->e) {
        if (e.k.is_null()) continue;
        if (!first) out += ", ";
        first = false;
        if (vw->ik == I_DICT_K) {
          if (!repr(e.k, out)) return false;
        } else if (vw->ik == I_DICT_V) {
          if (!repr(e.v, out)) return false;
        } else {
          out += '(';
          if (!repr(e.k, out)) return false;
          out += ", ";
          if (!repr(e.v, out)) return false;
          out += ')';
        }
      }
      out += "])";
      return true;
    }
    case K_FUNC:
      out += "<function ";
      out += static_cast<Func*>(o)->qualname->s;
      out += " at ";
      out += addr(o);
      out += '>';
      return true;
    case K_NATIVE:
      out += "<built-in function ";
      out += static_cast<Native*>(o)->name->s;
      out += '>';
      return true;
    case K_BOUND: {
      Bound* b = static_cast<Bound*>(o);
      out += "<bound method ";
      if (is_kind(b->fn, K_FUNC))
        out += static_cast<Func*>(b->fn.o)->qualname->s;
      else if (is_kind(b->fn, K_NATIVE))
        out += static_cast<Native*>(b->fn.o)->name->s;
      out += " of ";
      if (!repr(b->self, out)) return false;
      out += '>';
      return true;
    }
    case K_GEN:
      out += "<generator object ";
      out += static_cast<Gen*>(o)->name->s;
      out += " at ";
      out += addr(o);
      out += '>';
      return true;
    case K_TYPE: {
      Type* t = static_cast<Type*>(o);
      out += "<class '";
      if (!t->builtin) {
        Value m = dict_get_str(t->dict, s_module);
        if (is_kind(m, K_STR) && as_str(m)->s != "builtins") {
          out += as_str(m)->s;
          out += '.';
        }
        Value q = dict_get_str(t->dict, s_qualname);
        out += is_kind(q, K_STR) ? as_str(q)->s : t->name->s;
      } else {
        out += t->name->s;
      }
      out += "'>";
      return true;
    }
    case K_INST: {
      Inst* x = static_cast<Inst*>(o);
      Value m = lookup_type(x->type, s_repr);
      if (!m.is_null() && is_kind(m, K_FUNC)) {
        Value r;
        if (!call_nested(m, {v}, r)) return false;
        if (!is_kind(r, K_STR)) {
          raise_fmt(e_type, "__repr__ returned non-string (type %s)", tname(r));
          return false;
        }
        out += as_str(r)->s;
        return true;
      }
      if (x->type->is_exc) {
        out += x->type->name->s;
        auto& a = static_cast<Tuple*>(x->args.o)->v;
        if (a.size() == 1) {
          out += '(';
          if (!repr(a[0], out)) return false;
          out += ')';
          return true;
        }
        std::string t;
        if (!repr(x->args, t)) return false;
        out += t;
        return true;
      }
      out += '<';
      Value mod = dict_get_str(x->type->dict, s_module);
      if (is_kind(mod, K_STR)) {
        out += as_str(mod)->s;
        out += '.';
      }
      Value q = dict_get_str(x->type->dict, s_qualname);
      out += is_kind(q, K_STR) ? as_str(q)->s : x->type->name->s;
      out += " object at ";
      out += addr(o);
      out += '>';
      return true;
    }
    case K_RANGE: {
      Range* r = static_cast<Range*>(o);
      if (r->step == 1)
        snprintf(buf, sizeof buf, "range(%" PRId64 ", %" PRId64 ")", r->start, r->stop);
      else
        snprintf(buf, sizeof buf, "range(%" PRId64 ", %" PRId64 ", %" PRId64 ")", r->start, r->stop, r->step);
      out += buf;
      return true;
    }
    case K_SLICE: {
      Slice* s = static_cast<Slice*>(o);
      out += "slice(";
      if (!repr(s->lo, out)) return false;
      out += ", ";
      if (!repr(s->hi, out)) return false;
      out += ", ";
      if (!repr(s->step, out)) return false;
      out += ')';
      return true;
    }
    case K_HOST: {
      Host* h = static_cast<Host*>(o);
      out += h->cls->repr(*S, v);
      return true;
    }
    case K_ITER:
      out += "<iterator object at ";
      out += addr(o);
      out += '>';
      return true;
    case K_SUPER: out += "<super object>"; return true;
    case K_WRAP: out += "<"; out += tname(v); out += " object>"; return true;
    default:
      out += '<';
      out += tname(v);
      out += " object at ";
      out += addr(o);
      out += '>';
      return true;
  }
}

bool StateImpl::str(Value v, std::string& out) {
  if (is_kind(v, K_STR)) {
    out += as_str(v)->s;
    return true;
  }
  if (is_kind(v, K_INST)) {
    Inst* x = static_cast<Inst*>(v.o);
    Value m = lookup_type(x->type, s_str);
    if (!m.is_null() && is_kind(m, K_FUNC)) {
      Value r;
      if (!call_nested(m, {v}, r)) return false;
      if (!is_kind(r, K_STR)) {
        raise_fmt(e_type, "__str__ returned non-string (type %s)", tname(r));
        return false;
      }
      out += as_str(r)->s;
      return true;
    }
    if (x->type->is_exc && lookup_type(x->type, s_repr).is_null()) {
      auto& a = static_cast<Tuple*>(x->args.o)->v;
      if (a.empty()) return true;
      if (a.size() == 1) {
        if (x->type == e_key || is_subtype(x->type, e_key)) return repr(a[0], out);
        return str(a[0], out);
      }
      return repr(x->args, out);
    }
  }
  return repr(v, out);
}

// ---- format specs -----------------------------------------------------------------------------------------------------------
static std::string group_digits(const std::string& digits, char sep) {
  std::string out;
  int n = static_cast<int>(digits.size());
  for (int k = 0; k < n; k++) {
    out += digits[k];
    int left = n - 1 - k;
    if (left > 0 && left % 3 == 0) out += sep;
  }
  return out;
}

static std::string fmt_float(double d, char type, int prec, bool alt) {
  char buf[512];
  if (std::isinf(d) || std::isnan(d)) {
    std::string s = std::isnan(d) ? "nan" : "inf";
    if (type == 'F' || type == 'E' || type == 'G') for (char& c : s) c = static_cast<char>(toupper(c));
    return s;
  }
  char f[16];
  snprintf(f, sizeof f, "%%%s.%d%c", alt ? "#" : "", prec, type);
  snprintf(buf, sizeof buf, f, d);
  return buf;
}

bool format_spec(StateImpl* I, Value v, std::string_view spec, std::string& out) {
  if (is_kind(v, K_INST)) {
    Value m = I->lookup_type(I->type_of(v), I->intern("__format__"));
    if (!m.is_null() && is_kind(m, K_FUNC)) {
      Value r;
      if (!I->call_nested(m, {v, vobj(I->new_str(spec))}, r)) return false;
      if (!is_kind(r, K_STR)) {
        I->raise(I->e_type, "__format__ must return a str");
        return false;
      }
      out += as_str(r)->s;
      return true;
    }
  }
  if (spec.empty()) return I->str(v, out);
  // [[fill]align][sign][#][0][width][,_][.precision][type]
  std::size_t p = 0;
  char fill = ' ', align = 0, sign = '-', grouping = 0, type = 0;
  bool alt = false, zero = false;
  int width = -1, prec = -1;
  std::size_t fill_len = 1;
  std::string fills = " ";
  {
    std::size_t q = 0;
    if (!spec.empty()) {
      std::size_t cpn = 0;
      utf8_get(spec, cpn);
      if (cpn < spec.size() && strchr("<>=^", spec[cpn])) {
        fills = std::string(spec.substr(0, cpn));
        fill_len = cpn;
        align = spec[cpn];
        q = cpn + 1;
      } else if (strchr("<>=^", spec[0])) {
        align = spec[0];
        q = 1;
      }
    }
    p = q;
  }
  (void)fill_len;
  fill = fills[0];
  if (p < spec.size() && strchr("+- ", spec[p])) sign = spec[p++];
  if (p < spec.size() && spec[p] == '#') {
    alt = true;
    p++;
  }
  if (p < spec.size() && spec[p] == '0') {
    zero = true;
    p++;
  }
  while (p < spec.size() && isdigit(static_cast<unsigned char>(spec[p]))) width = add_digit(width < 0 ? 0 : width, spec[p++]);
  if (p < spec.size() && (spec[p] == ',' || spec[p] == '_')) grouping = spec[p++];
  if (p < spec.size() && spec[p] == '.') {
    p++;
    prec = 0;
    if (p >= spec.size() || !isdigit(static_cast<unsigned char>(spec[p]))) {
      I->raise(I->e_value, "Format specifier missing precision");
      return false;
    }
    while (p < spec.size() && isdigit(static_cast<unsigned char>(spec[p]))) prec = add_digit(prec, spec[p++]);
  }
  if (p < spec.size()) type = spec[p++];
  if (p != spec.size()) {
    I->raise(I->e_value, "Invalid format specifier '" + std::string(spec) + "' for object of type '" + I->tname(v) + "'");
    return false;
  }
  if (zero && !align) {
    fill = '0';
    fills = "0";
    align = '=';
  }
  std::string body, prefix;
  bool numeric = v.t == T_INT || v.t == T_BOOL || v.t == T_FLOAT;
  if (v.t == T_BOOL && !type) {
    body = v.i ? "True" : "False";
    numeric = false;
  } else if ((v.t == T_INT || v.t == T_BOOL) && (!type || strchr("dnxXobc", type))) {
    std::int64_t i = v.i;
    std::uint64_t mag = i < 0 ? 0 - static_cast<std::uint64_t>(i) : static_cast<std::uint64_t>(i);
    if (i < 0) prefix = "-";
    else if (sign == '+') prefix = "+";
    else if (sign == ' ') prefix = " ";
    char buf[80];
    if (type == 'c') {
      std::string cs;
      utf8_put(cs, static_cast<std::uint32_t>(i));
      body = cs;
      prefix.clear();
    } else if (type == 'x' || type == 'X') {
      snprintf(buf, sizeof buf, type == 'x' ? "%" PRIx64 : "%" PRIX64, mag);
      body = buf;
      if (alt) prefix += type == 'x' ? "0x" : "0X";
    } else if (type == 'o') {
      snprintf(buf, sizeof buf, "%" PRIo64, mag);
      body = buf;
      if (alt) prefix += "0o";
    } else if (type == 'b') {
      std::string b;
      if (!mag) b = "0";
      while (mag) {
        b.insert(b.begin(), static_cast<char>('0' + (mag & 1)));
        mag >>= 1;
      }
      body = b;
      if (alt) prefix += "0b";
    } else {
      snprintf(buf, sizeof buf, "%" PRIu64, mag);
      body = buf;
      if (grouping) body = group_digits(body, grouping);
    }
  } else if (numeric && (!type || strchr("eEfFgG%", type))) {
    double d = v.t == T_FLOAT ? v.d : static_cast<double>(v.i);
    bool neg = std::signbit(d) && !std::isnan(d);
    double a = neg ? -d : d;
    if (neg) prefix = "-";
    else if (sign == '+') prefix = "+";
    else if (sign == ' ') prefix = " ";
    if (!type) {
      if (prec < 0) {
        body = float_repr(a);
      } else {
        body = fmt_float(a, 'g', prec == 0 ? 1 : prec, alt);
        if (body.find_first_of(".einn") == std::string::npos) body += ".0";
      }
    } else if (type == '%') {
      body = fmt_float(a * 100, 'f', prec < 0 ? 6 : prec, alt) + "%";
    } else {
      body = fmt_float(a, type, prec < 0 ? 6 : prec, alt);
    }
    if (grouping) {
      std::size_t dot = body.find_first_of(".eE%");
      std::string ip = body.substr(0, dot), rest = dot == std::string::npos ? "" : body.substr(dot);
      body = group_digits(ip, grouping) + rest;
    }
  } else if (is_kind(v, K_STR) && (!type || type == 's')) {
    body = as_str(v)->s;
    if (prec >= 0) body = body.substr(0, utf8_offset(body, prec));
    numeric = false;
  } else if (!numeric && !is_kind(v, K_STR) && (!type || type == 's')) {
    if (!I->str(v, body)) return false;
    numeric = false;
    if (prec >= 0) body = body.substr(0, utf8_offset(body, prec));
  } else {
    I->raise(I->e_value, std::string("Unknown format code '") + type + "' for object of type '" + I->tname(v) + "'");
    return false;
  }
  if (!align) align = numeric ? '>' : '<';
  std::int64_t len = utf8_len(prefix) + utf8_len(body);
  std::int64_t pad = width > len ? width - len : 0;
  if (!I->reserve(static_cast<std::uint64_t>(pad) * fills.size() + prefix.size() + body.size())) return false;
  auto rep = [&](std::int64_t n) {
    std::string r;
    for (std::int64_t k = 0; k < n; k++) r += fills;
    return r;
  };
  (void)fill;
  switch (align) {
    case '<': out += prefix + body + rep(pad); break;
    case '>': out += rep(pad) + prefix + body; break;
    case '^': out += rep(pad / 2) + prefix + body + rep(pad - pad / 2); break;
    case '=':
      if (zero && grouping && fills == "0" && (v.t == T_INT || v.t == T_FLOAT)) {
        // zero padding with grouping keeps the separators: pad the digits first
        std::string digits;
        for (char c : body)
          if (c != grouping) digits += c;
        std::size_t dot = digits.find_first_of(".eE%");
        std::string ip = digits.substr(0, dot), rest = dot == std::string::npos ? "" : digits.substr(dot);
        std::string g = group_digits(ip, grouping) + rest;
        while (static_cast<std::int64_t>(prefix.size() + g.size()) < width) {
          ip.insert(ip.begin(), '0');
          g = group_digits(ip, grouping) + rest;
          if (g[0] == grouping) g = "0" + g;
        }
        out += prefix + g;
      } else {
        out += prefix + rep(pad) + body;
      }
      break;
  }
  return true;
}

// ---- % formatting -------------------------------------------------------------------------------------------------------------
// Parse a %-format string into parts. Syntax only: argument-count and mapping errors are raised at
// render time, since they depend on the runtime argument value.
static bool parse_format(StateImpl* I, std::string_view fmt, std::vector<FmtPart>& parts) {
  std::string literal;
  auto flush = [&]() {
    if (!literal.empty()) {
      FmtPart p;
      p.literal = true;
      p.text = literal;
      parts.push_back(std::move(p));
      literal.clear();
    }
  };
  for (std::size_t p = 0; p < fmt.size();) {
    if (fmt[p] != '%') {
      literal += fmt[p++];
      continue;
    }
    flush();
    p++;
    if (p >= fmt.size()) {
      I->raise(I->e_value, "incomplete format");
      return false;
    }
    FmtPart part;
    if (fmt[p] == '(') {
      std::size_t e = fmt.find(')', p);
      if (e == std::string_view::npos) {
        I->raise(I->e_value, "incomplete format");
        return false;
      }
      part.mapping = true;
      part.key = fmt.substr(p + 1, e - p - 1);
      p = e + 1;
    }
    while (p < fmt.size() && strchr("-+ #0", fmt[p])) part.flags += fmt[p++];
    if (p < fmt.size() && fmt[p] == '*') {
      part.star_width = true;
      p++;
    } else {
      while (p < fmt.size() && isdigit(static_cast<unsigned char>(fmt[p])))
        part.width = add_digit(part.width < 0 ? 0 : part.width, fmt[p++]);
    }
    if (p < fmt.size() && fmt[p] == '.') {
      p++;
      part.prec = 0;
      if (p < fmt.size() && fmt[p] == '*') {
        part.star_prec = true;
        p++;
      } else {
        while (p < fmt.size() && isdigit(static_cast<unsigned char>(fmt[p]))) part.prec = add_digit(part.prec, fmt[p++]);
      }
    }
    while (p < fmt.size() && strchr("hlL", fmt[p])) p++;
    if (p >= fmt.size()) {
      I->raise(I->e_value, "incomplete format");
      return false;
    }
    char t = fmt[p];
    part.index = static_cast<int>(p);
    p++;
    if (t == '%') {
      FmtPart pct;
      pct.literal = true;
      pct.text = "%";
      parts.push_back(std::move(pct));
      continue;
    }
    part.conv = t;
    parts.push_back(std::move(part));
  }
  flush();
  return true;
}

static bool render_format(StateImpl* I, const std::vector<FmtPart>& parts, Value args, std::string& out) {
  std::vector<Value> items;
  Dict* mapping = nullptr;
  if (is_kind(args, K_TUPLE)) {
    items = static_cast<Tuple*>(args.o)->v;
  } else {
    items.push_back(args);
    if (is_kind(args, K_DICT)) mapping = static_cast<Dict*>(args.o);
  }
  std::size_t ai = 0;
  bool used_mapping = false;
  auto next_arg = [&](Value& out_v) -> bool {
    if (ai >= items.size()) {
      I->raise(I->e_type, "not enough arguments for format string");
      return false;
    }
    out_v = items[ai++];
    return true;
  };
  for (const FmtPart& part : parts) {
    if (part.literal) {
      out += part.text;
      continue;
    }
    Value arg;
    bool have = false;
    if (part.mapping) {
      if (!mapping) {
        I->raise(I->e_type, "format requires a mapping");
        return false;
      }
      Value key = vobj(I->new_str(part.key));
      bool ok;
      if (!I->dict_get(mapping, key, arg, ok)) {
        if (ok) {
          I->exc = I->new_exc(I->e_key, "");
          static_cast<Tuple*>(static_cast<Inst*>(I->exc.o)->args.o)->v[0] = key;
        }
        return false;
      }
      have = true;
      used_mapping = true;
    }
    const std::string& flags = part.flags;
    int width = part.width, prec = part.prec;
    if (part.star_width) {
      Value w;
      if (!next_arg(w)) return false;
      width = static_cast<int>(w.i > 100000000 ? 100000000 : w.i < -100000000 ? -100000000 : w.i);
    }
    if (part.star_prec) {
      Value w;
      if (!next_arg(w)) return false;
      prec = static_cast<int>(w.i);
    }
    char t = part.conv;
    if (!have && !next_arg(arg)) return false;
    std::string body;
    bool left = flags.find('-') != std::string::npos;
    bool zero = flags.find('0') != std::string::npos && !left;
    std::string sign;
    switch (t) {
      case 's':
        if (!I->str(arg, body)) return false;
        if (prec >= 0) body = body.substr(0, utf8_offset(body, prec));
        zero = false;
        break;
      case 'r':
        if (!I->repr(arg, body)) return false;
        if (prec >= 0) body = body.substr(0, utf8_offset(body, prec));
        zero = false;
        break;
      case 'a':
        if (is_kind(arg, K_STR)) {
          repr_str(as_str(arg)->s, body, true);
        } else if (!I->repr(arg, body)) {
          return false;
        }
        if (prec >= 0) body = body.substr(0, utf8_offset(body, prec));
        zero = false;
        break;
      case 'd':
      case 'i':
      case 'u':
      case 'x':
      case 'X':
      case 'o':
      case 'c': {
        std::int64_t i;
        if (arg.is_int()) {
          i = arg.i;
        } else if (arg.t == T_FLOAT && t != 'c' && t != 'x' && t != 'X' && t != 'o') {
          if (std::isnan(arg.d) || std::isinf(arg.d)) {
            I->raise(std::isnan(arg.d) ? I->e_value : I->e_overflow, std::isnan(arg.d) ? "cannot convert float NaN to integer" : "cannot convert float infinity to integer");
            return false;
          }
          i = static_cast<std::int64_t>(arg.d);
        } else if (t == 'c' && is_kind(arg, K_STR) && I->str_len(as_str(arg)) == 1) {
          body = as_str(arg)->s;
          zero = false;
          break;
        } else {
          if (t == 'c')
            I->raise_fmt(I->e_type, "%%c requires an int or a unicode character, not %s", I->tname(arg));
          else
            I->raise_fmt(I->e_type, "%%%c format: %s is required, not %s", t, (t == 'x' || t == 'X' || t == 'o') ? "an integer" : "a real number", I->tname(arg));
          return false;
        }
        if (t == 'c') {
          utf8_put(body, static_cast<std::uint32_t>(i));
          zero = false;
          break;
        }
        std::uint64_t mag = i < 0 ? 0 - static_cast<std::uint64_t>(i) : static_cast<std::uint64_t>(i);
        char buf[80];
        snprintf(buf, sizeof buf, t == 'x' ? "%" PRIx64 : t == 'X' ? "%" PRIX64 : t == 'o' ? "%" PRIo64 : "%" PRIu64, mag);
        body = buf;
        if (prec >= 0)
          while (static_cast<int>(body.size()) < prec) body.insert(body.begin(), '0');
        if (flags.find('#') != std::string::npos) body = (t == 'x' ? "0x" : t == 'X' ? "0X" : t == 'o' ? "0o" : "") + body;
        sign = i < 0 ? "-" : flags.find('+') != std::string::npos ? "+" : flags.find(' ') != std::string::npos ? " " : "";
        break;
      }
      case 'f':
      case 'F':
      case 'e':
      case 'E':
      case 'g':
      case 'G': {
        double d;
        if (arg.t == T_FLOAT)
          d = arg.d;
        else if (arg.is_int())
          d = static_cast<double>(arg.i);
        else {
          I->raise_fmt(I->e_type, "must be real number, not %s", I->tname(arg));
          return false;
        }
        bool neg = std::signbit(d) && !std::isnan(d);
        body = fmt_float(neg ? -d : d, t, prec < 0 ? 6 : prec, flags.find('#') != std::string::npos);
        sign = neg ? "-" : flags.find('+') != std::string::npos ? "+" : flags.find(' ') != std::string::npos ? " " : "";
        break;
      }
      default:
        I->raise_fmt(I->e_value, "unsupported format character '%c' (0x%x) at index %d", t, t, part.index);
        return false;
    }
    std::int64_t len = utf8_len(body) + static_cast<std::int64_t>(sign.size());
    std::int64_t pad = width > len ? width - len : 0;
    if (!I->reserve(static_cast<std::uint64_t>(pad) + body.size())) return false;
    if (left)
      out += sign + body + std::string(pad, ' ');
    else if (zero)
      out += sign + std::string(pad, '0') + body;
    else
      out += std::string(pad, ' ') + sign + body;
  }
  if (!used_mapping && ai < items.size() && !mapping) {
    I->raise(I->e_type, "not all arguments converted during string formatting");
    return false;
  }
  return true;
}

bool percent_format(StateImpl* I, Str* fmt_str, Value args, std::string& out) {
  auto it = I->fmt_cache.find(fmt_str);
  if (it == I->fmt_cache.end()) {
    std::vector<FmtPart> parts;
    if (!parse_format(I, fmt_str->s, parts)) return false;
    it = I->fmt_cache.emplace(fmt_str, std::move(parts)).first;
  }
  return render_format(I, it->second, args, out);
}

bool percent_format(StateImpl* I, std::string_view fmt, Value args, std::string& out) {
  return percent_format(I, I->intern(fmt), args, out);
}

// ---- the public value API ---------------------------------------------------------------------------------------------------
Value CallArgs::kw(std::string_view name) const {
  for (int k = 0; k < nkw; k++)
    if (as_str(kwnames[k])->s == name) return kwvals[k];
  return Value::null();
}

bool HostClass::getattr(State&, Value, std::string_view, Value&) { return false; }
bool HostClass::setattr(State&, Value, std::string_view, Value) { return false; }
NRes HostClass::call(State& S, Value self, const CallArgs&) {
  return S.error("TypeError", std::string("'") + S.type_name(self) + "' object is not callable");
}
void HostClass::trace(State&, void*) {}
void HostClass::finalize(void*) {}
std::string HostClass::repr(State&, Value self) {
  char b[64];
  snprintf(b, sizeof b, "<%s object at %p>", name, static_cast<void*>(self.o));
  return b;
}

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
Value Ref::get() const { return S_ ? S_->pinned(slot_) : Value::null(); }
void Ref::set(Value v) {
  if (S_) S_->set_pinned(slot_, v);
}

int State::pin(Value v) {
  if (!I->free_pins.empty()) {
    int k = I->free_pins.back();
    I->free_pins.pop_back();
    I->pins[k] = v;
    return k;
  }
  I->pins.push_back(v);
  return static_cast<int>(I->pins.size()) - 1;
}
void State::unpin(int slot) {
  if (slot < 0) return;
  I->pins[slot] = Value::null();
  I->free_pins.push_back(slot);
}
Value State::pinned(int slot) { return slot < 0 ? Value::null() : I->pins[slot]; }
void State::set_pinned(int slot, Value v) {
  if (slot >= 0) I->pins[slot] = v;
}
void State::mark(Value v) { I->mark(v); }

Value State::str(std::string_view s) { return vobj(I->new_str(s)); }
Value State::list(const std::vector<Value>& items) {
  List* l = I->new_list();
  l->v = items;
  return vobj(l);
}
Value State::tuple(const std::vector<Value>& items) {
  Tuple* t = I->new_tuple();
  t->v = items;
  return vobj(t);
}
Value State::dict() { return vobj(I->new_dict()); }
Value State::set(const std::vector<Value>& items) {
  Dict* d = I->new_dict(K_SET);
  for (const Value& v : items) I->dict_set(d, v, Value());
  return vobj(d);
}
void State::list_append(Value l, Value v) {
  if (is_kind(l, K_LIST)) I->list_push(static_cast<List*>(l.o), v);
}
bool State::dict_set(Value d, Value k, Value v) {
  if (!is_kind(d, K_DICT) && !is_kind(d, K_SET)) return false;
  bool r = I->dict_set(static_cast<Dict*>(d.o), k, v);
  if (!r) I->exc = Value::null();
  return r;
}
Value State::dict_get(Value d, Value k) {
  if (!is_kind(d, K_DICT) && !is_kind(d, K_SET)) return Value::null();
  Value out;
  bool ok;
  if (!I->dict_get(static_cast<Dict*>(d.o), k, out, ok)) {
    if (!ok) I->exc = Value::null();
    return Value::null();
  }
  return out;
}
bool State::dict_del(Value d, Value k) {
  if (!is_kind(d, K_DICT) && !is_kind(d, K_SET)) return false;
  bool found;
  if (!I->dict_del(static_cast<Dict*>(d.o), k, found)) I->exc = Value::null();
  return found;
}

Kind State::kind(Value v) {
  switch (v.t) {
    case T_NULL:
    case T_NONE: return Kind::None;
    case T_BOOL: return Kind::Bool;
    case T_INT: return Kind::Int;
    case T_FLOAT: return Kind::Float;
    case T_OBJ: break;
  }
  switch (v.o->kind) {
    case K_STR: return Kind::Str;
    case K_LIST: return Kind::List;
    case K_TUPLE: return Kind::Tuple;
    case K_DICT: return Kind::Dict;
    case K_SET: return Kind::Set;
    case K_FUNC:
    case K_NATIVE: return Kind::Function;
    case K_BOUND: return Kind::Method;
    case K_GEN: return Kind::Generator;
    case K_TYPE: return Kind::Type;
    case K_INST: return Kind::Instance;
    case K_HOST: return Kind::Host;
    default: return Kind::Other;
  }
}
std::string_view State::str_view(Value v) { return is_kind(v, K_STR) ? std::string_view(as_str(v)->s) : std::string_view(); }
std::size_t State::len(Value v) {
  if (v.t != T_OBJ) return 0;
  switch (v.o->kind) {
    case K_STR: return static_cast<std::size_t>(I->str_len(as_str(v)));
    case K_LIST: return static_cast<List*>(v.o)->v.size();
    case K_TUPLE: return static_cast<Tuple*>(v.o)->v.size();
    case K_DICT:
    case K_SET: return static_cast<Dict*>(v.o)->used;
    default: return 0;
  }
}
Value State::item(Value seq, std::size_t i) {
  if (is_kind(seq, K_LIST) && i < static_cast<List*>(seq.o)->v.size()) return static_cast<List*>(seq.o)->v[i];
  if (is_kind(seq, K_TUPLE) && i < static_cast<Tuple*>(seq.o)->v.size()) return static_cast<Tuple*>(seq.o)->v[i];
  return Value::null();
}
void State::items(Value c, const std::function<void(Value, Value)>& f) {
  if (!is_kind(c, K_DICT) && !is_kind(c, K_SET)) return;
  Dict* d = static_cast<Dict*>(c.o);
  std::vector<DEntry> snapshot = d->e;
  for (DEntry& e : snapshot)
    if (!e.k.is_null()) f(e.k, c.o->kind == K_SET ? Value::null() : e.v);
}
std::string State::type_name(Value v) { return I->tname(v); }
Value State::instance_dict(Value v) {
  if (!is_kind(v, K_INST)) return Value::null();
  Inst* x = static_cast<Inst*>(v.o);
  if (!x->dict) x->dict = I->new_dict();
  return vobj(x->dict);
}
std::string State::repr(Value v) {
  std::string out;
  if (!I->repr(v, out)) I->exc = Value::null();
  return out;
}
std::string State::to_str(Value v) {
  std::string out;
  if (!I->str(v, out)) I->exc = Value::null();
  return out;
}
bool State::truthy(Value v) {
  bool ok;
  bool r = I->truthy(v, ok);
  if (!ok) I->exc = Value::null();
  return r;
}
bool State::equal(Value a, Value b) {
  bool ok;
  bool r = I->eq(a, b, ok);
  if (!ok) I->exc = Value::null();
  return r;
}

NRes State::error(std::string_view type, std::string_view msg) {
  Type* t = I->exc_type_named(type);
  if (!t) t = I->e_runtime;
  return I->raise(t, msg);
}
NRes State::raise(Value exc) { return I->raise_value(exc); }

Value State::host_object(HostClass* cls, void* data) {
  Host* h = I->alloc<Host>(K_HOST);
  h->cls = cls;
  h->data = data;
  return vobj(h);
}
void* State::host_data(Value v) { return is_kind(v, K_HOST) ? static_cast<Host*>(v.o)->data : nullptr; }
HostClass* State::host_class(Value v) { return is_kind(v, K_HOST) ? static_cast<Host*>(v.o)->cls : nullptr; }

}  // namespace py
}  // namespace nfcast
