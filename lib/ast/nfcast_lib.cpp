// nfcast: State::load, the standard library (base without files and without coroutines, string with Lua patterns and
// format, table, math). Behavior and messages follow Lua 5.4.
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include "nfcast_impl.hpp"
#include "../ffi/nfcffi_cdef.hpp"

#include <deque>
#include <map>
#include <memory>

namespace nfcast {

Closure* State::load(std::string_view code, const std::string& chunkname, std::string* err) {
  if (code.size() >= 4 && code.substr(0, 4) == "\x1bLua") return load_binary(*this, code, chunkname, err);
  Proto* p = parse_chunk(*this, code, chunkname, err);
  if (!p) return nullptr;
  Closure* cl = new_closure(*this, p, 0);
  p->release();  // the closure holds the only reference now
  return cl;
}

void register_function(State& S, Table* t, const char* prefix, const char* name, NativeFn fn) {
  std::string qualified = std::string(prefix) + name;
  Native* n = S.new_native(fn, S.keep_name(qualified));
  t->set_str(S, S.str(name), Value::function(n));
}

namespace {

// ---- argument checking (messages as luaL_check*) ----------------------------------------------------------------------
[[noreturn]] void type_err(State& S, Args a, int i, const char* fname, const char* expected) {
  const char* got = i > a.n ? "no value" : State::type_name(a.v[i - 1]);
  S.arg_error(i, fname, std::string(expected) + " expected, got " + got);
}

std::int64_t check_int(State& S, Args a, int i, const char* fname) {
  if (i <= a.n) {
    Value n;
    const Value& v = a.v[i - 1];
    if (v.t == T_INT) return v.i;
    if (to_number(v, &n)) {
      if (n.t == T_INT) return n.i;
      std::int64_t r;
      if (float_to_integer(n.d, &r) || (S.lua51 && float_to_integer(std::trunc(n.d), &r))) return r;
      S.arg_error(i, fname, "number has no integer representation");
    }
  }
  type_err(S, a, i, fname, "number");
}

std::int64_t opt_int(State& S, Args a, int i, const char* fname, std::int64_t def) {
  if (i > a.n || a.v[i - 1].is_nil()) return def;
  return check_int(S, a, i, fname);
}

double check_num(State& S, Args a, int i, const char* fname) {
  if (i <= a.n) {
    Value n;
    if (to_number(a.v[i - 1], &n)) return n.t == T_INT ? static_cast<double>(n.i) : n.d;
  }
  type_err(S, a, i, fname, "number");
}

// A string argument; a number is converted in place.
String* check_str(State& S, Args a, int i, const char* fname) {
  if (i <= a.n) {
    Value& v = a.v[i - 1];
    if (v.t == T_STR) return v.s();
    if (v.is_number()) {
      v = Value::str(S.str(number_to_string(v, S.lua51)));
      return v.s();
    }
  }
  type_err(S, a, i, fname, "string");
}

Table* check_table(State& S, Args a, int i, const char* fname) {
  if (i <= a.n && a.v[i - 1].t == T_TAB) return a.v[i - 1].tab();
  type_err(S, a, i, fname, "table");
}

void check_any(State& S, Args a, int i, const char* fname) {
  if (i > a.n) S.arg_error(i, fname, "value expected");
}

// The position "chunk:line:" of the function at LEVEL on the call stack as Lua counts it: level 1 is the caller of the running
// native function, and a native function in between (pcall calling a function) takes a level and has no position.
std::string where(State& S, int level) {
  Frame* f = S.cur;
  int lvl = 1;
  if (S.nfn) {
    if (level == 1) return "";
    lvl = 2;
  }
  while (f) {
    if (lvl == level) return f->cl->proto->chunk + ":" + std::to_string(f->line) + ": ";
    ++lvl;
    if (f->native_below) {
      if (lvl == level) return "";
      ++lvl;
    }
    f = f->prev;
  }
  return "";
}

// ==================================================================================================================
// base library
// ==================================================================================================================
void b_print(State& S, Args a, Rets& r, Native&) {
  (void)r;
  std::string out;
  for (int i = 0; i < a.n; ++i) {
    if (i) out += '\t';
    out += S.tostring(a.v[i]);
  }
  out += '\n';
  std::fwrite(out.data(), 1, out.size(), stdout);
}

void b_type(State& S, Args a, Rets& r, Native&) {
  check_any(S, a, 1, "type");
  r.push(S.strv(State::type_name(a.v[0])));
}

void b_tostring(State& S, Args a, Rets& r, Native&) {
  check_any(S, a, 1, "tostring");
  if (a.v[0].t == T_STR) {
    r.push(a.v[0]);
    return;
  }
  auto text = S.tostring(a.v[0]);
  count_bytes(0, text.size());
  r.push(S.strv(text));
}

void b_tonumber(State& S, Args a, Rets& r, Native&) {
  if (a.n < 2 || a.v[1].is_nil()) {
    check_any(S, a, 1, "tonumber");
    Value out;
    if (a.v[0].is_number()) {
      r.push(a.v[0]);
    } else if (a.v[0].t == T_STR && S.lua51 && string_to_number(a.v[0].s()->view(), &out)) {
      r.push(Value::number(out.t == T_INT ? static_cast<double>(out.i) : out.d));
    } else if (a.v[0].t == T_STR && (count_bytes(a.v[0].s()->len, 0), true) && string_to_number(a.v[0].s()->view(), &out)) {
      r.push(out);
    } else {
      r.push(Value());
    }
    return;
  }
  std::int64_t base = check_int(S, a, 2, "tonumber");
  if (a.v[0].t != T_STR) type_err(S, a, 1, "tonumber", "string");
  if (base < 2 || base > 36) S.arg_error(2, "tonumber", "base out of range");
  std::string_view sv = a.v[0].s()->view();
  count_bytes(sv.size(), 0);
  std::size_t i = 0;
  while (i < sv.size() && std::isspace(static_cast<unsigned char>(sv[i]))) ++i;
  bool neg = false;
  if (i < sv.size() && sv[i] == '-') {
    neg = true;
    ++i;
  } else if (i < sv.size() && sv[i] == '+') {
    ++i;
  }
  if (i >= sv.size() || !std::isalnum(static_cast<unsigned char>(sv[i]))) {
    r.push(Value());
    return;
  }
  std::uint64_t n = 0;
  for (; i < sv.size() && std::isalnum(static_cast<unsigned char>(sv[i])); ++i) {
    int c = static_cast<unsigned char>(sv[i]);
    int d = std::isdigit(c) ? c - '0' : std::toupper(c) - 'A' + 10;
    if (d >= base) {
      r.push(Value());
      return;
    }
    n = n * static_cast<std::uint64_t>(base) + static_cast<std::uint64_t>(d);
  }
  while (i < sv.size() && std::isspace(static_cast<unsigned char>(sv[i]))) ++i;
  if (i != sv.size()) {
    r.push(Value());
    return;
  }
  r.push(Value::integer(static_cast<std::int64_t>(neg ? 0u - n : n)));
}

void b_next(State& S, Args a, Rets& r, Native&) {
  Table* t = check_table(S, a, 1, "next");
  Value k = a[1], v;
  if (t->next(S, k, v)) {
    count_bytes(2 * sizeof(Value), 0);
    r.push(k);
    r.push(v);
  } else {
    r.push(Value());
  }
}

void b_ipairs_iter(State& S, Args a, Rets& r, Native&) {
  std::int64_t i = check_int(S, a, 2, "ipairs") + 1;
  Value v;
  if (a.v[0].t == T_TAB) {
    v = a.v[0].tab()->get_int(i);
    if (v.is_nil() && a.v[0].tab()->meta) v = index_slow(S, a.v[0], Value::integer(i), nullptr);
  } else {
    v = index_slow(S, a.v[0], Value::integer(i), nullptr);
  }
  if (v.is_nil()) {
    r.push(Value());
    return;
  }
  count_bytes(sizeof(Value), 0);
  r.push(Value::integer(i));
  r.push(v);
}

void b_ipairs(State& S, Args a, Rets& r, Native&) {
  check_any(S, a, 1, "ipairs");
  r.push(Value::function(S.ipairs_iter));
  r.push(a.v[0]);
  r.push(Value::integer(0));
}

void b_pairs(State& S, Args a, Rets& r, Native&) {
  check_any(S, a, 1, "pairs");
  Value mm = tm_value(S, a.v[0], TM_PAIRS);
  if (!mm.is_nil()) {
    Rets res;
    Value args1[1] = {a.v[0]};
    S.call(mm, args1, 1, res);
    for (int i = 0; i < 3; ++i) r.push(i < res.n ? res.p[i] : Value());
    return;
  }
  check_table(S, a, 1, "pairs");
  r.push(Value::function(S.next_fn));
  r.push(a.v[0]);
  r.push(Value());
}

void b_rawget(State& S, Args a, Rets& r, Native&) {
  Table* t = check_table(S, a, 1, "rawget");
  check_any(S, a, 2, "rawget");
  count_bytes(sizeof(Value), 0);
  r.push(t->get(a.v[1]));
}

void b_rawset(State& S, Args a, Rets& r, Native&) {
  Table* t = check_table(S, a, 1, "rawset");
  check_any(S, a, 2, "rawset");
  check_any(S, a, 3, "rawset");
  if (a.v[1].is_nil()) S.rt_error("table index is nil");
  if (a.v[1].t == T_FLT && a.v[1].d != a.v[1].d) S.rt_error("table index is NaN");
  count_bytes(0, sizeof(Value));
  t->set(S, a.v[1], a.v[2]);
  r.push(a.v[0]);
}

void b_rawequal(State& S, Args a, Rets& r, Native&) {
  check_any(S, a, 1, "rawequal");
  check_any(S, a, 2, "rawequal");
  r.push(Value::boolean(raw_equal(a.v[0], a.v[1])));
}

void b_rawlen(State& S, Args a, Rets& r, Native&) {
  if (a.n >= 1 && a.v[0].t == T_TAB) r.push(Value::integer(a.v[0].tab()->length()));
  else if (a.n >= 1 && a.v[0].t == T_STR) r.push(Value::integer(a.v[0].s()->len));
  else S.arg_error(1, "rawlen", "table or string expected");
}

void b_setmetatable(State& S, Args a, Rets& r, Native&) {
  Table* t = check_table(S, a, 1, "setmetatable");
  if (a.n < 2 || !(a.v[1].is_nil() || a.v[1].t == T_TAB)) type_err(S, a, 2, "setmetatable", "nil or table");
  if (t->meta && !t->meta->get_str(tm_string(S, TM_METATABLE)).is_nil()) S.rt_error("cannot change a protected metatable");
  t->meta = a.v[1].is_nil() ? nullptr : a.v[1].tab();
  r.push(a.v[0]);
}

void b_getmetatable(State& S, Args a, Rets& r, Native&) {
  check_any(S, a, 1, "getmetatable");
  Table* mt = get_metatable(S, a.v[0]);
  if (!mt) {
    r.push(Value());
    return;
  }
  Value prot = mt->get_str(tm_string(S, TM_METATABLE));
  r.push(prot.is_nil() ? Value::table(mt) : prot);
}

void b_assert(State& S, Args a, Rets& r, Native&) {
  check_any(S, a, 1, "assert");
  if (a.v[0].truthy()) {
    for (int i = 0; i < a.n; ++i) r.push(a.v[i]);
    return;
  }
  if (a.n >= 2) S.error(a.v[1]);
  S.rt_error("assertion failed!");
}

void b_error(State& S, Args a, Rets&, Native&) {
  Value msg = a[0];
  std::int64_t level = opt_int(S, a, 2, "error", 1);
  if (msg.t == T_STR && level > 0) msg = S.strv(where(S, static_cast<int>(level)) + std::string(msg.s()->view()));
  S.error(msg);
}

void b_pcall(State& S, Args a, Rets& r, Native&) {
  check_any(S, a, 1, "pcall");
  Frame* saved_cur = S.cur;
  int saved_depth = S.depth, saved_pcall = S.pcall_depth;
  Value* saved_top = S.top;
  Node* saved_where = S.call_where;
  Native* saved_native = S.cur_native;
  bool saved_nfn = S.nfn;
  Rets inner;
  ++S.pcall_depth;
  try {
    call_value(S, a.v[0], a.v + 1, a.n - 1, inner, nullptr);
  } catch (Thrown& t) {
    S.cur = saved_cur;
    S.depth = saved_depth;
    S.pcall_depth = saved_pcall;
    S.top = saved_top;
    S.call_where = saved_where;
    S.cur_native = saved_native;
    S.nfn = saved_nfn;
    r.push(Value::boolean(false));
    r.push(t.v);
    return;
  }
  S.pcall_depth = saved_pcall;
  r.push(Value::boolean(true));
  for (int i = 0; i < inner.n; ++i) r.push(inner.p[i]);
}

void b_xpcall(State& S, Args a, Rets& r, Native&) {
  if (a.n < 2) S.arg_error(2, "xpcall", "value expected");
  Frame* saved_cur = S.cur;
  int saved_depth = S.depth, saved_pcall = S.pcall_depth;
  Value* saved_top = S.top;
  Node* saved_where = S.call_where;
  Native* saved_native = S.cur_native;
  bool saved_nfn = S.nfn;
  Rets inner;
  ++S.pcall_depth;
  Value fn = a.v[0], handler = a.v[1];
  // the callee must sit just before its arguments: put it over the handler's slot, and root the handler elsewhere
  a.v[1] = fn;
  S.extra_roots.push_back(handler);
  struct Unroot {
    State& S;
    ~Unroot() { S.extra_roots.pop_back(); }
  } unroot{S};
  try {
    call_value(S, fn, a.v + 2, a.n - 2, inner, nullptr);
  } catch (Thrown& t) {
    S.cur = saved_cur;
    S.depth = saved_depth;
    S.pcall_depth = saved_pcall;
    S.top = saved_top;
    S.call_where = saved_where;
    S.cur_native = saved_native;
    S.nfn = saved_nfn;
    Value ev = t.v;
    Rets hr;
    S.call(handler, &ev, 1, hr);  // the handler runs after unwinding (no stack for it to inspect)
    r.push(Value::boolean(false));
    for (int i = 0; i < hr.n; ++i) r.push(hr.p[i]);
    return;
  }
  S.pcall_depth = saved_pcall;
  r.push(Value::boolean(true));
  for (int i = 0; i < inner.n; ++i) r.push(inner.p[i]);
}

void b_select(State& S, Args a, Rets& r, Native&) {
  if (a.n >= 1 && a.v[0].t == T_STR && a.v[0].s()->len == 1 && a.v[0].s()->data()[0] == '#') {
    r.push(Value::integer(a.n - 1));
    return;
  }
  std::int64_t n = check_int(S, a, 1, "select");
  std::int64_t cnt = a.n - 1;  // the values after the selector sit at a.v[1..cnt]
  if (n < 0) n = cnt + 1 + n;
  else if (n > cnt) n = cnt + 1;
  if (n < 1) S.arg_error(1, "select", "index out of range");
  for (std::int64_t i = n; i <= cnt; ++i) r.push(a.v[i]);
}

void b_collectgarbage(State& S, Args a, Rets& r, Native&) {
  std::string opt = a.n >= 1 && a.v[0].t == T_STR ? std::string(a.v[0].s()->view()) : "collect";
  if (opt == "collect") {
    S.collect();
    r.push(Value::integer(0));
  } else if (opt == "count") {
    r.push(Value::number(static_cast<double>(S.gc_bytes()) / 1024.0));
  } else if (opt == "step") {
    S.collect();
    r.push(Value::boolean(true));
  } else if (opt == "isrunning") {
    r.push(Value::boolean(true));
  } else if (opt == "incremental" || opt == "generational") {
    r.push(S.strv("incremental"));
  } else if (opt == "setpause") {  // the pause in percent (State::gc_pause); returns the previous one
    int prev = S.gc_pause;
    if (a.n >= 2 && a.v[1].is_number()) {
      double p = a.v[1].t == T_INT ? static_cast<double>(a.v[1].i) : a.v[1].d;
      S.gc_pause = p < 100 ? 100 : p > 1000000 ? 1000000 : static_cast<int>(p);
    }
    r.push(Value::integer(prev));
  } else if (opt == "stop" || opt == "restart" || opt == "setstepmul") {
    r.push(Value::integer(0));
  } else {
    S.arg_error(1, "collectgarbage", "invalid option '" + opt + "'");
  }
}

std::string chunk_id(const std::string& source) {
  if (!source.empty() && (source[0] == '=' || source[0] == '@')) return source.substr(1);
  std::size_t nl = source.find('\n');
  const std::size_t bufflen = 45;
  std::string out = "[string \"";
  if (source.size() < bufflen && nl == std::string::npos) {
    out += source;
  } else {
    std::size_t n = nl != std::string::npos ? nl : source.size();
    if (n > bufflen) n = bufflen;
    out += source.substr(0, n) + "...";
  }
  return out + "\"]";
}

void b_load(State& S, Args a, Rets& r, Native&) {
  if (a.n < 1 || a.v[0].t != T_STR) type_err(S, a, 1, "load", "string");  // only string chunks
  std::string code(a.v[0].s()->view());
  std::string name = chunk_id(a.n >= 2 && a.v[1].t == T_STR ? std::string(a.v[1].s()->view()) : code);
  if (a.n >= 4 && !a.v[3].is_nil()) S.rt_error("load: a custom environment is not supported");
  std::string err;
  Closure* cl = S.load(code, name, &err);
  if (!cl) {
    r.push(Value());
    r.push(S.strv(err));
    return;
  }
  r.push(Value::function(cl));
}

// ==================================================================================================================
// string library
// ==================================================================================================================
std::int64_t posrelat_start(std::int64_t pos, std::size_t len) {
  if (pos > 0) return pos;
  if (pos == 0) return 1;
  if (pos < -static_cast<std::int64_t>(len)) return 1;
  return static_cast<std::int64_t>(len) + pos + 1;
}

std::int64_t getendpos(std::int64_t pos, std::size_t len) {
  if (pos > static_cast<std::int64_t>(len)) return static_cast<std::int64_t>(len);
  if (pos >= 0) return pos;
  if (pos < -static_cast<std::int64_t>(len)) return 0;
  return static_cast<std::int64_t>(len) + pos + 1;
}

void s_len(State& S, Args a, Rets& r, Native&) { r.push(Value::integer(check_str(S, a, 1, "len")->len)); }

void s_sub(State& S, Args a, Rets& r, Native&) {
  String* s = check_str(S, a, 1, "sub");
  std::int64_t i = posrelat_start(check_int(S, a, 2, "sub"), s->len);
  std::int64_t j = getendpos(opt_int(S, a, 3, "sub", -1), s->len);
  std::uint64_t n = i <= j ? static_cast<std::uint64_t>(j - i + 1) : 0;
  count_bytes(n, n);
  if (i <= j) r.push(S.strv(std::string_view(s->data() + i - 1, static_cast<std::size_t>(j - i + 1))));
  else r.push(S.strv(""));
}

void s_upper(State& S, Args a, Rets& r, Native&) {
  String* s = check_str(S, a, 1, "upper");
  std::string out(s->view());
  for (char& c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  count_bytes(out.size(), out.size());
  r.push(S.strv(out));
}

void s_lower(State& S, Args a, Rets& r, Native&) {
  String* s = check_str(S, a, 1, "lower");
  std::string out(s->view());
  for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  count_bytes(out.size(), out.size());
  r.push(S.strv(out));
}

void s_reverse(State& S, Args a, Rets& r, Native&) {
  String* s = check_str(S, a, 1, "reverse");
  std::string out(s->view());
  std::reverse(out.begin(), out.end());
  count_bytes(out.size(), out.size());
  r.push(S.strv(out));
}

void s_rep(State& S, Args a, Rets& r, Native&) {
  String* s = check_str(S, a, 1, "rep");
  std::int64_t n = check_int(S, a, 2, "rep");
  std::string sep = a.n >= 3 && !a.v[2].is_nil() ? std::string(check_str(S, a, 3, "rep")->view()) : "";
  if (n <= 0) {
    r.push(S.strv(""));
    return;
  }
  std::uint64_t total = (static_cast<std::uint64_t>(s->len) + sep.size()) * static_cast<std::uint64_t>(n);
  if (total > (1ull << 31)) S.rt_error("resulting string too large");
  std::string out;
  out.reserve(static_cast<std::size_t>(total));
  for (std::int64_t i = 0; i < n; ++i) {
    out.append(s->data(), s->len);
    if (i + 1 < n) out += sep;
  }
  count_bytes(out.size(), out.size());
  r.push(S.strv(out));
}

void s_byte(State& S, Args a, Rets& r, Native&) {
  String* s = check_str(S, a, 1, "byte");
  std::int64_t pi = opt_int(S, a, 2, "byte", 1);
  std::int64_t i = posrelat_start(pi, s->len);
  std::int64_t j = getendpos(opt_int(S, a, 3, "byte", pi), s->len);
  if (i <= j) count_bytes(static_cast<std::uint64_t>(j - i + 1), 0);
  for (std::int64_t k = i; k <= j; ++k) r.push(Value::integer(static_cast<unsigned char>(s->data()[k - 1])));
}

void s_char(State& S, Args a, Rets& r, Native&) {
  std::string out;
  for (int i = 1; i <= a.n; ++i) {
    std::int64_t c = check_int(S, a, i, "char");
    if (static_cast<std::uint64_t>(c) > 255) S.arg_error(i, "char", "value out of range");
    out.push_back(static_cast<char>(c));
  }
  count_bytes(0, out.size());
  r.push(S.strv(out));
}

// ---- patterns (a port of lstrlib's matcher) ----
const int kMaxCaptures = 32;
const int kCapUnfinished = -1;
const int kCapPosition = -2;
const int kMaxCCalls = 200;
const char kEsc = '%';

struct MatchState {
  State* S;
  const char* src_init;
  const char* src_end;
  const char* p_end;
  int matchdepth;
  int level;
  struct {
    const char* init;
    std::ptrdiff_t len;
  } capture[kMaxCaptures];
#ifdef NFCAST_COUNT_NODES
  std::uint64_t reads;  // the subject bytes the matcher read, a byte read again after backtracking counted again
#endif
};
#ifdef NFCAST_COUNT_NODES
inline void examined(MatchState* ms, std::size_t n) { ms->reads += n; }
// the reads since the last call, charged to the running line
inline void count_match(MatchState* ms, std::uint64_t store = 0) {
  count_bytes(ms->reads, store);
  ms->reads = 0;
}
#else
inline void examined(MatchState*, std::size_t) {}
inline void count_match(MatchState*, std::uint64_t = 0) {}
#endif

inline int uchar(char c) { return static_cast<unsigned char>(c); }

const char* match(MatchState* ms, const char* s, const char* p);

int check_capture(MatchState* ms, int l) {
  l -= '1';
  if (l < 0 || l >= ms->level || ms->capture[l].len == kCapUnfinished) ms->S->rt_error("invalid capture index %" + std::to_string(l + 1));
  return l;
}

int capture_to_close(MatchState* ms) {
  int level = ms->level;
  for (level--; level >= 0; level--)
    if (ms->capture[level].len == kCapUnfinished) return level;
  ms->S->rt_error("invalid pattern capture");
}

const char* class_end(MatchState* ms, const char* p) {
  if (p == ms->p_end) ms->S->rt_error("malformed pattern (ends with '%')");
  switch (*p++) {
    case kEsc:
      if (p == ms->p_end) ms->S->rt_error("malformed pattern (ends with '%')");
      return p + 1;
    case '[':
      if (*p == '^') p++;
      do {
        if (p == ms->p_end) ms->S->rt_error("malformed pattern (missing ']')");
        if (*(p++) == kEsc && p < ms->p_end) p++;
      } while (*p != ']');
      return p + 1;
    default: return p;
  }
}

int match_class(int c, int cl) {
  int res;
  switch (std::tolower(cl)) {
    case 'a': res = std::isalpha(c); break;
    case 'c': res = std::iscntrl(c); break;
    case 'd': res = std::isdigit(c); break;
    case 'g': res = std::isgraph(c); break;
    case 'l': res = std::islower(c); break;
    case 'p': res = std::ispunct(c); break;
    case 's': res = std::isspace(c); break;
    case 'u': res = std::isupper(c); break;
    case 'w': res = std::isalnum(c); break;
    case 'x': res = std::isxdigit(c); break;
    default: return cl == c;
  }
  if (std::isupper(cl)) res = !res;
  return res;
}

int match_bracket_class(int c, const char* p, const char* ec) {
  int sig = 1;
  if (*(p + 1) == '^') {
    sig = 0;
    p++;
  }
  while (++p < ec) {
    if (*p == kEsc) {
      p++;
      if (match_class(c, uchar(*p))) return sig;
    } else if (*(p + 1) == '-' && (p + 2 < ec)) {
      p += 2;
      if (uchar(*(p - 2)) <= c && c <= uchar(*p)) return sig;
    } else if (uchar(*p) == c) {
      return sig;
    }
  }
  return !sig;
}

int single_match(MatchState* ms, const char* s, const char* p, const char* ep) {
  if (s >= ms->src_end) return 0;
  examined(ms, 1);
  int c = uchar(*s);
  switch (*p) {
    case '.': return 1;
    case kEsc: return match_class(c, uchar(*(p + 1)));
    case '[': return match_bracket_class(c, p, ep - 1);
    default: return uchar(*p) == c;
  }
}

const char* match_balance(MatchState* ms, const char* s, const char* p) {
  if (p >= ms->p_end - 1) ms->S->rt_error("malformed pattern (missing arguments to '%b')");
  if (s < ms->src_end) examined(ms, 1);
  if (*s != *p) return nullptr;
  int b = *p, e = *(p + 1), cont = 1;
  while (++s < ms->src_end) {
    examined(ms, 1);
    if (*s == e) {
      if (--cont == 0) return s + 1;
    } else if (*s == b) {
      cont++;
    }
  }
  return nullptr;
}

const char* max_expand(MatchState* ms, const char* s, const char* p, const char* ep) {
  std::ptrdiff_t i = 0;
  while (single_match(ms, s + i, p, ep)) i++;
  while (i >= 0) {
    const char* res = match(ms, s + i, ep + 1);
    if (res) return res;
    i--;
  }
  return nullptr;
}

const char* min_expand(MatchState* ms, const char* s, const char* p, const char* ep) {
  for (;;) {
    const char* res = match(ms, s, ep + 1);
    if (res != nullptr) return res;
    if (single_match(ms, s, p, ep)) s++;
    else return nullptr;
  }
}

const char* start_capture(MatchState* ms, const char* s, const char* p, int what) {
  int level = ms->level;
  if (level >= kMaxCaptures) ms->S->rt_error("too many captures");
  ms->capture[level].init = s;
  ms->capture[level].len = what;
  ms->level = level + 1;
  const char* res = match(ms, s, p);
  if (res == nullptr) ms->level--;
  return res;
}

const char* end_capture(MatchState* ms, const char* s, const char* p) {
  int l = capture_to_close(ms);
  ms->capture[l].len = s - ms->capture[l].init;
  const char* res = match(ms, s, p);
  if (res == nullptr) ms->capture[l].len = kCapUnfinished;
  return res;
}

const char* match_capture(MatchState* ms, const char* s, int l) {
  l = check_capture(ms, l);
  std::size_t len = static_cast<std::size_t>(ms->capture[l].len);
  if (static_cast<std::size_t>(ms->src_end - s) < len) return nullptr;
  examined(ms, len);
  return std::memcmp(ms->capture[l].init, s, len) == 0 ? s + len : nullptr;
}

const char* match(MatchState* ms, const char* s, const char* p) {
  if (ms->matchdepth-- == 0) ms->S->rt_error("pattern too complex");
init:
  if (p != ms->p_end) {
    switch (*p) {
      case '(':
        if (*(p + 1) == ')') s = start_capture(ms, s, p + 2, kCapPosition);
        else s = start_capture(ms, s, p + 1, kCapUnfinished);
        break;
      case ')': s = end_capture(ms, s, p + 1); break;
      case '$':
        if ((p + 1) != ms->p_end) goto dflt;
        s = (s == ms->src_end) ? s : nullptr;
        break;
      case kEsc:
        switch (*(p + 1)) {
          case 'b':
            s = match_balance(ms, s, p + 2);
            if (s != nullptr) {
              p += 4;
              goto init;
            }
            break;
          case 'f': {
            p += 2;
            if (*p != '[') ms->S->rt_error("missing '[' after '%f' in pattern");
            const char* ep = class_end(ms, p);
            char previous = (s == ms->src_init) ? '\0' : *(s - 1);
            examined(ms, (s != ms->src_init) + (s < ms->src_end));
            if (!match_bracket_class(uchar(previous), p, ep - 1) && match_bracket_class(uchar(*s), p, ep - 1)) {
              p = ep;
              goto init;
            }
            s = nullptr;
            break;
          }
          case '0': case '1': case '2': case '3': case '4': case '5': case '6': case '7': case '8': case '9':
            s = match_capture(ms, s, uchar(*(p + 1)));
            if (s != nullptr) {
              p += 2;
              goto init;
            }
            break;
          default: goto dflt;
        }
        break;
      default:
      dflt: {
        const char* ep = class_end(ms, p);
        if (!single_match(ms, s, p, ep)) {
          if (*ep == '*' || *ep == '?' || *ep == '-') {
            p = ep + 1;
            goto init;
          }
          s = nullptr;
        } else {
          switch (*ep) {
            case '?': {
              const char* res = match(ms, s + 1, ep + 1);
              if (res != nullptr) {
                s = res;
              } else {
                p = ep + 1;
                goto init;
              }
              break;
            }
            case '+': s++; s = max_expand(ms, s, p, ep); break;
            case '*': s = max_expand(ms, s, p, ep); break;
            case '-': s = min_expand(ms, s, p, ep); break;
            default:
              s++;
              p = ep;
              goto init;
          }
        }
        break;
      }
    }
  }
  ms->matchdepth++;
  return s;
}

Value get_one_capture(MatchState* ms, int l, const char* s, const char* e) {
  if (l >= ms->level) {
    if (l != 0) ms->S->rt_error("invalid capture index %" + std::to_string(l + 1));
    return ms->S->strv(std::string_view(s, static_cast<std::size_t>(e - s)));
  }
  std::ptrdiff_t capl = ms->capture[l].len;
  if (capl == kCapUnfinished) ms->S->rt_error("unfinished capture");
  if (capl == kCapPosition) return Value::integer(ms->capture[l].init - ms->src_init + 1);
  return ms->S->strv(std::string_view(ms->capture[l].init, static_cast<std::size_t>(capl)));
}

int push_captures(MatchState* ms, const char* s, const char* e, Rets& r) {
  int nlevels = (ms->level == 0 && s) ? 1 : ms->level;
  for (int i = 0; i < nlevels; ++i) r.push(get_one_capture(ms, i, s, e));
  return nlevels;
}

void prep_state(MatchState* ms, State* S, const char* s, std::size_t ls, const char* p, std::size_t lp) {
  ms->S = S;
  ms->matchdepth = kMaxCCalls;
  ms->src_init = s;
  ms->src_end = s + ls;
  ms->p_end = p + lp;
  ms->level = 0;
#ifdef NFCAST_COUNT_NODES
  ms->reads = 0;
#endif
}

bool no_specials(const char* p, std::size_t l) {
  for (std::size_t i = 0; i < l; ++i)
    if (std::strchr("^$*+?.([%-", p[i]) && p[i] != '\0') return false;
  return true;
}

const char* mem_find(const char* s1, std::size_t l1, const char* s2, std::size_t l2) {
  if (l2 == 0) return s1;
  if (l2 > l1) return nullptr;
  const char* init;
  l2--;
  l1 = l1 - l2;
  while (l1 > 0 && (init = static_cast<const char*>(std::memchr(s1, *s2, l1))) != nullptr) {
    init++;
    if (std::memcmp(init, s2 + 1, l2) == 0) return init - 1;
    l1 -= static_cast<std::size_t>(init - s1);
    s1 = init;
  }
  return nullptr;
}

void str_find_aux(State& S, Args a, Rets& r, bool find) {
  const char* fname = find ? "find" : "match";
  String* ss = check_str(S, a, 1, fname);
  String* ps = check_str(S, a, 2, fname);
  const char *s = ss->data(), *p = ps->data();
  std::size_t ls = ss->len, lp = ps->len;
  std::int64_t init = posrelat_start(opt_int(S, a, 3, fname, 1), ls) - 1;
  if (init > static_cast<std::int64_t>(ls)) {
    r.push(Value());
    return;
  }
  if (find && ((a.n >= 4 && a.v[3].truthy()) || no_specials(p, lp))) {
    const char* s2 = mem_find(s + init, ls - static_cast<std::size_t>(init), p, lp);
    count_bytes(s2 ? static_cast<std::uint64_t>(s2 + lp - (s + init)) : ls - static_cast<std::size_t>(init), 0);
    if (s2) {
      r.push(Value::integer(s2 - s + 1));
      r.push(Value::integer(static_cast<std::int64_t>(s2 - s + static_cast<std::ptrdiff_t>(lp))));
      return;
    }
  } else {
    MatchState ms;
    const char* s1 = s + init;
    bool anchor = *p == '^';
    if (anchor) {
      p++;
      lp--;
    }
    prep_state(&ms, &S, s, ls, p, lp);
    do {
      ms.level = 0;
      ms.matchdepth = kMaxCCalls;
      const char* e = match(&ms, s1, p);
      if (e != nullptr) {
        count_match(&ms);
        if (find) {
          r.push(Value::integer(s1 - s + 1));
          r.push(Value::integer(e - s));
          push_captures(&ms, nullptr, nullptr, r);
        } else {
          push_captures(&ms, s1, e, r);
        }
        return;
      }
    } while (s1++ < ms.src_end && !anchor);
    count_match(&ms);
  }
  r.push(Value());
}

void s_find(State& S, Args a, Rets& r, Native&) { str_find_aux(S, a, r, true); }
void s_match(State& S, Args a, Rets& r, Native&) { str_find_aux(S, a, r, false); }

// gmatch keeps its state in a table held as the iterator's upvalue: [1] subject, [2] pattern, [3] position, [4] last match
void gmatch_iter(State& S, Args, Rets& r, Native& self) {
  Table* st = self.up.tab();
  String* ss = st->get_int(1).s();
  String* ps = st->get_int(2).s();
  std::int64_t pos = st->get_int(3).i, last = st->get_int(4).i;
  MatchState ms;
  prep_state(&ms, &S, ss->data(), ss->len, ps->data(), ps->len);
  for (const char* src = ss->data() + pos; src <= ms.src_end; src++) {
    ms.level = 0;
    ms.matchdepth = kMaxCCalls;
    const char* e = match(&ms, src, ps->data());
    if (e != nullptr && (e - ss->data()) != last) {
      std::int64_t np = e - ss->data();
      count_match(&ms);
      st->set_int(S, 3, Value::integer(np));
      st->set_int(S, 4, Value::integer(np));
      push_captures(&ms, src, e, r);
      return;
    }
  }
  count_match(&ms);
  st->set_int(S, 3, Value::integer(static_cast<std::int64_t>(ss->len) + 1));
  r.push(Value());
}

void s_gmatch(State& S, Args a, Rets& r, Native&) {
  String* ss = check_str(S, a, 1, "gmatch");
  String* ps = check_str(S, a, 2, "gmatch");
  std::int64_t init = posrelat_start(opt_int(S, a, 3, "gmatch", 1), ss->len) - 1;
  if (init > static_cast<std::int64_t>(ss->len)) init = static_cast<std::int64_t>(ss->len) + 1;
  Table* st = S.new_table(4, 0);
  Value stv = Value::table(st);
  st->set_int(S, 1, Value::str(ss));
  st->set_int(S, 2, Value::str(ps));
  st->set_int(S, 3, Value::integer(init));
  st->set_int(S, 4, Value::integer(-1));
  r.push(Value::function(S.new_native(gmatch_iter, "gmatch_iter", nullptr, stv)));
}

void add_s(MatchState* ms, std::string& b, const char* s, const char* e, String* news) {
  const char* p = news->data();
  std::size_t l = news->len;
  for (std::size_t i = 0; i < l; ++i) {
    if (p[i] != kEsc) {
      b.push_back(p[i]);
      continue;
    }
    ++i;
    if (p[i] == kEsc) {
      b.push_back(kEsc);
    } else if (p[i] == '0') {
      b.append(s, static_cast<std::size_t>(e - s));
    } else if (std::isdigit(uchar(p[i]))) {
      Value v = get_one_capture(ms, p[i] - '1', s, e);
      if (v.t == T_STR) b.append(v.s()->data(), v.s()->len);
      else b += number_to_string(v, ms->S->lua51);
    } else if (ms->S->lua51) {
      b.push_back(p[i]);
    } else {
      ms->S->rt_error("invalid use of '%' in replacement string");
    }
  }
}

void s_gsub(State& S, Args a, Rets& r, Native&) {
  String* srcs = check_str(S, a, 1, "gsub");
  String* ps = check_str(S, a, 2, "gsub");
  const char* src = srcs->data();
  const char* p = ps->data();
  std::size_t srcl = srcs->len, lp = ps->len;
  const char* lastmatch = nullptr;
  Value repl = a[2];
  if (!(repl.t == T_STR || repl.is_number() || repl.t == T_TAB || repl.t == T_FUN)) type_err(S, a, 3, "gsub", "string/function/table");
  if (repl.is_number()) {
    a.v[2] = Value::str(S.str(number_to_string(repl, S.lua51)));
    repl = a.v[2];
  }
  std::int64_t max_s = opt_int(S, a, 4, "gsub", static_cast<std::int64_t>(srcl) + 1);
  bool anchor = *p == '^';
  if (anchor) {
    p++;
    lp--;
  }
  std::int64_t n = 0;
  std::string b;
  MatchState ms;
  prep_state(&ms, &S, src, srcl, p, lp);
  while (n < max_s) {
    ms.level = 0;
    ms.matchdepth = kMaxCCalls;
    const char* e = match(&ms, src, p);
    if (e != nullptr && e != lastmatch) {
      n++;
      // the replacement value for this match
      if (repl.t == T_STR) {
        add_s(&ms, b, src, e, repl.s());
      } else {
        Value result;
        if (repl.t == T_FUN) {
          Rets caps;
          push_captures(&ms, src, e, caps);
          Rets res;
          S.call(repl, caps.p, caps.n, res);
          result = res.first();
        } else {
          Value key = get_one_capture(&ms, 0, src, e);
          result = repl.tab()->get(key);
          if (result.is_nil() && repl.tab()->meta) result = index_slow(S, repl, key, nullptr);
        }
        if (!result.truthy()) {
          b.append(src, static_cast<std::size_t>(e - src));
        } else if (result.t == T_STR) {
          b.append(result.s()->data(), result.s()->len);
        } else if (result.is_number()) {
          b += number_to_string(result, S.lua51);
        } else {
          S.rt_error(std::string("invalid replacement value (a ") + State::type_name(result) + ")");
        }
      }
      src = lastmatch = e;
    } else if (src < ms.src_end) {
      examined(&ms, 1);  // copied to the result
      b.push_back(*src++);
    } else {
      break;
    }
    if (anchor) break;
  }
  b.append(src, static_cast<std::size_t>(ms.src_end - src));
  examined(&ms, static_cast<std::size_t>(ms.src_end - src));
  count_match(&ms, b.size());
  r.push(S.strv(b));
  r.push(Value::integer(n));
}

// ---- string.format ----
const char* const kFmtFlagsF = "-+#0 ";
const char* const kFmtFlagsX = "-#0";
const char* const kFmtFlagsI = "-+0 ";
const char* const kFmtFlagsU = "-0";
const char* const kFmtFlagsC = "-";

const char* get2digits(const char* s) {
  if (std::isdigit(uchar(*s))) {
    s++;
    if (std::isdigit(uchar(*s))) s++;
  }
  return s;
}

void check_format(State& S, const char* form, const char* flags, bool precision) {
  const char* spec = form + 1;
  spec += std::strspn(spec, flags);
  if (*spec != '0') {
    spec = get2digits(spec);
    if (*spec == '.' && precision) {
      spec++;
      spec = get2digits(spec);
    }
  }
  if (!std::isalpha(uchar(*spec))) S.rt_error(std::string("invalid conversion specification: '") + form + "'");
}

void add_quoted(std::string& b, const char* s, std::size_t len) {
  b.push_back('"');
  while (len--) {
    if (*s == '"' || *s == '\\' || *s == '\n') {
      b.push_back('\\');
      b.push_back(*s);
    } else if (std::iscntrl(uchar(*s))) {
      char buff[10];
      if (!std::isdigit(uchar(*(s + 1)))) std::snprintf(buff, sizeof buff, "\\%d", uchar(*s));
      else std::snprintf(buff, sizeof buff, "\\%03d", uchar(*s));
      b += buff;
    } else {
      b.push_back(*s);
    }
    s++;
  }
  b.push_back('"');
}

void s_format(State& S, Args a, Rets& r, Native&) {
  String* fs = check_str(S, a, 1, "format");
  const char* strfrmt = fs->data();
  const char* strfrmt_end = strfrmt + fs->len;
  int arg = 1;
  std::string b;
  while (strfrmt < strfrmt_end) {
    if (*strfrmt != kEsc) {
      b.push_back(*strfrmt++);
    } else if (*++strfrmt == kEsc) {
      b.push_back(*strfrmt++);
    } else {
      char form[32];
      char buff[512];
      int nb = 0;
      if (++arg > a.n) S.arg_error(arg, "format", "no value");
      std::size_t len = std::strspn(strfrmt, "-+#0 123456789.");
      len++;
      if (len >= 32 - 10) S.rt_error("invalid format (too long)");
      form[0] = '%';
      std::memcpy(form + 1, strfrmt, len);
      form[len + 1] = '\0';
      strfrmt += len - 1;
      char spec = *strfrmt++;
      auto addlen = [&](const char* lenmod) {
        std::size_t l = std::strlen(form);
        std::size_t lm = std::strlen(lenmod);
        char sp = form[l - 1];
        std::strcpy(form + l - 1, lenmod);
        form[l + lm - 1] = sp;
        form[l + lm] = '\0';
      };
      switch (spec) {
        case 'c':
          check_format(S, form, kFmtFlagsC, false);
          nb = std::snprintf(buff, sizeof buff, form, static_cast<int>(check_int(S, a, arg, "format")));
          break;
        case 'd': case 'i': case 'u': case 'o': case 'x': case 'X': {
          const char* flags = (spec == 'd' || spec == 'i') ? kFmtFlagsI : (spec == 'u') ? kFmtFlagsU : kFmtFlagsX;
          std::int64_t n = check_int(S, a, arg, "format");
          check_format(S, form, flags, true);
          addlen("ll");
          nb = std::snprintf(buff, sizeof buff, form, static_cast<long long>(n));
          break;
        }
        case 'a': case 'A':
          check_format(S, form, kFmtFlagsF, true);
          nb = std::snprintf(buff, sizeof buff, form, check_num(S, a, arg, "format"));
          break;
        case 'f': case 'e': case 'E': case 'g': case 'G': {
          double n = check_num(S, a, arg, "format");
          check_format(S, form, kFmtFlagsF, true);
          if (spec == 'f') {
            std::vector<char> big(420 + 32);
            nb = std::snprintf(big.data(), big.size(), form, n);
            b.append(big.data(), static_cast<std::size_t>(nb));
            nb = 0;
          } else {
            nb = std::snprintf(buff, sizeof buff, form, n);
          }
          break;
        }
        case 'p': {
          check_format(S, form, kFmtFlagsC, false);
          const void* p = a.v[arg - 1].is_gc() ? static_cast<const void*>(a.v[arg - 1].o) : nullptr;
          if (p == nullptr) {
            form[std::strlen(form) - 1] = 's';
            nb = std::snprintf(buff, sizeof buff, form, "(null)");
          } else {
            nb = std::snprintf(buff, sizeof buff, form, p);
          }
          break;
        }
        case 'q': {
          if (form[2] != '\0') S.rt_error("specifier '%q' cannot have modifiers");
          const Value& v = a.v[arg - 1];
          if (v.t == T_STR) {
            add_quoted(b, v.s()->data(), v.s()->len);
          } else if (v.t == T_INT) {
            if (v.i == INT64_MIN) b += "0x8000000000000000";
            else b += std::to_string(v.i);
          } else if (v.t == T_FLT) {
            if (v.d == HUGE_VAL) b += "1e9999";
            else if (v.d == -HUGE_VAL) b += "-1e9999";
            else if (v.d != v.d) b += "(0/0)";
            else nb = std::snprintf(buff, sizeof buff, "%a", v.d);
          } else if (v.t == T_NIL || v.is_bool()) {
            b += S.tostring(v);
          } else {
            S.arg_error(arg, "format", "value has no literal form");
          }
          break;
        }
        case 's': {
          std::string str = S.tostring(a.v[arg - 1]);
          if (form[2] == '\0') {
            b += str;
          } else {
            if (str.find('\0') != std::string::npos) S.arg_error(arg, "format", "string contains zeros");
            check_format(S, form, kFmtFlagsC, true);
            if (std::strchr(form, '.') == nullptr && str.size() >= 100) {
              b += str;
            } else {
              std::vector<char> big(str.size() + 128);
              nb = std::snprintf(big.data(), big.size(), form, str.c_str());
              b.append(big.data(), static_cast<std::size_t>(nb));
              nb = 0;
            }
          }
          break;
        }
        default: S.rt_error(std::string("invalid conversion '") + form + "' to 'format'");
      }
      if (nb > 0) b.append(buff, static_cast<std::size_t>(nb));
    }
  }
  count_bytes(0, b.size());
  r.push(S.strv(b));
}

// ==================================================================================================================
// table library
// ==================================================================================================================
std::int64_t len_of(State& S, Args a, int i, const char* fname) {
  Table* t = check_table(S, a, i, fname);
  if (!t->meta) return t->length();
  Value n = len_slow(S, a.v[i - 1], nullptr);
  if (n.t != T_INT) S.rt_error("object length is not an integer");
  return n.i;
}

Value geti(State& S, const Value& t, std::int64_t i) {
  Table* tb = t.tab();
  count_bytes(sizeof(Value), 0);
  Value v = tb->get_int(i);
  if (v.is_nil() && tb->meta) return index_slow(S, t, Value::integer(i), nullptr);
  return v;
}

void seti(State& S, const Value& t, std::int64_t i, const Value& v) {
  Table* tb = t.tab();
  count_bytes(0, sizeof(Value));
  if (tb->meta) setindex_slow(S, t, Value::integer(i), v, nullptr);
  else tb->set_int(S, i, v);
}

void t_insert(State& S, Args a, Rets&, Native&) {
  std::int64_t e = len_of(S, a, 1, "insert") + 1;
  std::int64_t pos;
  switch (a.n) {
    case 2: pos = e; break;
    case 3: {
      pos = check_int(S, a, 2, "insert");
      if (S.lua51 && pos > e) e = pos;
      if (S.lua51 && pos < 1) {  // no error there, and the items from POS on move up
        for (std::int64_t i = e; i > pos; --i) seti(S, a.v[0], i, geti(S, a.v[0], i - 1));
        break;
      }
      if (static_cast<std::uint64_t>(pos) - 1u >= static_cast<std::uint64_t>(e)) S.arg_error(2, "insert", "position out of bounds");
      for (std::int64_t i = e; i > pos; --i) seti(S, a.v[0], i, geti(S, a.v[0], i - 1));
      break;
    }
    default: S.rt_error("wrong number of arguments to 'insert'");
  }
  seti(S, a.v[0], pos, a.v[a.n - 1]);
}

void t_remove(State& S, Args a, Rets& r, Native&) {
  std::int64_t size = len_of(S, a, 1, "remove");
  std::int64_t pos = opt_int(S, a, 2, "remove", size);
  if (S.lua51 && (pos < 1 || pos > size)) return;
  if (a.n >= 2 && pos != size && static_cast<std::uint64_t>(pos) - 1u > static_cast<std::uint64_t>(size))
    S.arg_error(2, "remove", "position out of bounds");
  Value res = geti(S, a.v[0], pos);
  r.push(res);
  for (; pos < size; ++pos) seti(S, a.v[0], pos, geti(S, a.v[0], pos + 1));
  seti(S, a.v[0], pos, Value());
}

void t_concat(State& S, Args a, Rets& r, Native&) {
  std::int64_t last = len_of(S, a, 1, "concat");
  std::string sep = a.n >= 2 && !a.v[1].is_nil() ? std::string(check_str(S, a, 2, "concat")->view()) : "";
  std::int64_t i = opt_int(S, a, 3, "concat", 1);
  std::int64_t j = opt_int(S, a, 4, "concat", last);
  std::string b;
  for (; i <= j; ++i) {
    Value v = geti(S, a.v[0], i);
    if (v.t == T_STR) b.append(v.s()->data(), v.s()->len);
    else if (v.is_number()) b += number_to_string(v, S.lua51);
    else S.rt_error(std::string("invalid value (") + State::type_name(v) + ") at index " + std::to_string(i) + " in table for 'concat'");
    if (i != j) b += sep;
  }
  count_bytes(b.size(), b.size());
  r.push(S.strv(b));
}

void t_unpack(State& S, Args a, Rets& r, Native&) {
  Value t = a[0];
  std::int64_t i = opt_int(S, a, 2, "unpack", 1);
  std::int64_t e = a.n >= 3 && !a.v[2].is_nil() ? check_int(S, a, 3, "unpack") : (t.t == T_TAB ? len_of(S, a, 1, "unpack") : 0);
  if (t.t != T_TAB && !(t.t == T_STR)) type_err(S, a, 1, "unpack", "table");
  if (i > e) return;
  std::uint64_t n = static_cast<std::uint64_t>(e) - static_cast<std::uint64_t>(i);
  if (n >= 1000000u) S.rt_error("too many results to unpack");
  for (std::int64_t k = i; k <= e; ++k) r.push(t.t == T_TAB ? geti(S, t, k) : Value());
}

void t_pack(State& S, Args a, Rets& r, Native&) {
  count_bytes(0, sizeof(Value) * static_cast<std::size_t>(a.n + 1));
  Table* t = S.new_table(static_cast<std::uint32_t>(a.n), 1);
  for (int i = 0; i < a.n; ++i) t->set_int(S, i + 1, a.v[i]);
  t->set_str(S, S.str("n"), Value::integer(a.n));
  r.push(Value::table(t));
}

void t_move(State& S, Args a, Rets& r, Native&) {
  std::int64_t f = check_int(S, a, 2, "move");  // the numbers first, then the tables, as ltablib.c
  std::int64_t e = check_int(S, a, 3, "move");
  std::int64_t t = check_int(S, a, 4, "move");
  int tt = a.n >= 5 && !a.v[4].is_nil() ? 5 : 1;
  check_table(S, a, 1, "move");
  check_table(S, a, tt, "move");
  if (e >= f) {
    if (!(f > 0 || e < INT64_MAX + f)) S.arg_error(3, "move", "too many elements to move");
    if (t > INT64_MAX - (e - f)) S.arg_error(4, "move", "destination wrap around");
    if (t > e || t <= f || (tt != 1 && !raw_equal(a.v[0], a.v[tt - 1]))) {
      for (std::int64_t i = 0; i <= e - f; ++i) seti(S, a.v[tt - 1], t + i, geti(S, a.v[0], f + i));
    } else {
      for (std::int64_t i = e - f; i >= 0; --i) seti(S, a.v[tt - 1], t + i, geti(S, a.v[0], f + i));
    }
  }
  r.push(a.v[tt - 1]);
}

// A merge sort: it never reads out of bounds, whatever the comparison function does (an inconsistent one just gives some
// order). Elements are rooted while the comparison function (script code) runs.
struct Sorter {
  State& S;
  Value cmp;
  bool has_cmp;
  bool less(const Value& x, const Value& y) {
    if (!has_cmp) return less_slow(S, x, y);
    Value args[2] = {x, y};
    Rets res;
    S.call(cmp, args, 2, res);
    return res.first().truthy();
  }
  void sort(std::vector<Value>& v) {
    std::vector<Value> tmp(v.size());
    msort(v, tmp, 0, v.size());
  }
  void msort(std::vector<Value>& v, std::vector<Value>& tmp, std::size_t lo, std::size_t hi) {
    if (hi - lo < 2) return;
    std::size_t mid = lo + (hi - lo) / 2;
    msort(v, tmp, lo, mid);
    msort(v, tmp, mid, hi);
    std::size_t i = lo, j = mid, k = lo;
    count_bytes(2 * sizeof(Value) * (hi - lo), 2 * sizeof(Value) * (hi - lo));  // into TMP and back
    while (i < mid && j < hi) {
      if (less(v[j], v[i])) tmp[k++] = v[j++];
      else tmp[k++] = v[i++];
    }
    while (i < mid) tmp[k++] = v[i++];
    while (j < hi) tmp[k++] = v[j++];
    for (k = lo; k < hi; ++k) v[k] = tmp[k];
  }
};

void t_sort(State& S, Args a, Rets&, Native&) {
  std::int64_t n = len_of(S, a, 1, "sort");
  if (n < 2) return;
  if (n >= INT32_MAX) S.arg_error(1, "sort", "array too big");
  Sorter so{S, Value(), false};
  if (a.n >= 2 && !a.v[1].is_nil()) {
    if (a.v[1].t != T_FUN) type_err(S, a, 2, "sort", "function");
    so.cmp = a.v[1];
    so.has_cmp = true;
  }
  std::vector<Value> v;
  v.reserve(static_cast<std::size_t>(n));
  for (std::int64_t i = 1; i <= n; ++i) v.push_back(geti(S, a.v[0], i));
  std::size_t root_base = S.extra_roots.size();
  S.extra_roots.insert(S.extra_roots.end(), v.begin(), v.end());
  struct Unroot {
    State& S;
    std::size_t base;
    ~Unroot() { S.extra_roots.resize(base); }
  } unroot{S, root_base};
  so.sort(v);
  for (std::int64_t i = 1; i <= n; ++i) seti(S, a.v[0], i, v[static_cast<std::size_t>(i - 1)]);
}

// ==================================================================================================================
// math library
// ==================================================================================================================
void push_numint(State& S, Rets& r, double d) {
  std::int64_t n;
  if (!S.lua51 && float_to_integer(d, &n)) r.push(Value::integer(n));
  else r.push(Value::number(d));
}

void m_floor(State& S, Args a, Rets& r, Native&) {
  if (a.n >= 1 && a.v[0].t == T_INT) {
    r.push(a.v[0]);
    return;
  }
  push_numint(S, r, std::floor(check_num(S, a, 1, "floor")));
}

void m_ceil(State& S, Args a, Rets& r, Native&) {
  if (a.n >= 1 && a.v[0].t == T_INT) {
    r.push(a.v[0]);
    return;
  }
  push_numint(S, r, std::ceil(check_num(S, a, 1, "ceil")));
}

void m_abs(State& S, Args a, Rets& r, Native&) {
  if (a.n >= 1 && a.v[0].t == T_INT) {
    std::int64_t n = a.v[0].i;
    if (n < 0) n = static_cast<std::int64_t>(0u - static_cast<std::uint64_t>(n));
    r.push(Value::integer(n));
  } else {
    r.push(Value::number(std::fabs(check_num(S, a, 1, "abs"))));
  }
}

void m_fmod(State& S, Args a, Rets& r, Native&) {
  if (a.n >= 2 && a.v[0].t == T_INT && a.v[1].t == T_INT) {
    std::int64_t d = a.v[1].i;
    if (static_cast<std::uint64_t>(d) + 1u <= 1u) {
      if (d == 0) S.arg_error(2, "fmod", "zero");
      r.push(Value::integer(0));
    } else {
      r.push(Value::integer(a.v[0].i % d));
    }
  } else {
    // The second argument is checked first: the reference Lua 5.4 (built by gcc) evaluates the arguments of C's fmod from the
    // right, so `math.fmod(nil, nil)` names argument #2 there. Two calls in one argument list would leave the order to the compiler.
    double y = check_num(S, a, 2, "fmod");
    double x = check_num(S, a, 1, "fmod");
    r.push(Value::number(std::fmod(x, y)));
  }
}

void m_modf(State& S, Args a, Rets& r, Native&) {
  if (a.n >= 1 && a.v[0].t == T_INT) {
    r.push(a.v[0]);
    r.push(Value::number(0));
    return;
  }
  double n = check_num(S, a, 1, "modf");
  double ip = n < 0 ? std::ceil(n) : std::floor(n);
  push_numint(S, r, ip);
  r.push(Value::number(n == ip ? 0.0 : n - ip));
}

void m_sqrt(State& S, Args a, Rets& r, Native&) { r.push(Value::number(std::sqrt(check_num(S, a, 1, "sqrt")))); }
void m_sin(State& S, Args a, Rets& r, Native&) { r.push(Value::number(std::sin(check_num(S, a, 1, "sin")))); }
void m_cos(State& S, Args a, Rets& r, Native&) { r.push(Value::number(std::cos(check_num(S, a, 1, "cos")))); }
void m_tan(State& S, Args a, Rets& r, Native&) { r.push(Value::number(std::tan(check_num(S, a, 1, "tan")))); }
void m_asin(State& S, Args a, Rets& r, Native&) { r.push(Value::number(std::asin(check_num(S, a, 1, "asin")))); }
void m_acos(State& S, Args a, Rets& r, Native&) { r.push(Value::number(std::acos(check_num(S, a, 1, "acos")))); }
void m_exp(State& S, Args a, Rets& r, Native&) { r.push(Value::number(std::exp(check_num(S, a, 1, "exp")))); }

void m_atan(State& S, Args a, Rets& r, Native&) {
  double y = check_num(S, a, 1, "atan");
  double x = a.n >= 2 && !a.v[1].is_nil() ? check_num(S, a, 2, "atan") : 1.0;
  r.push(Value::number(std::atan2(y, x)));
}

void m_log(State& S, Args a, Rets& r, Native&) {
  double x = check_num(S, a, 1, "log");
  double res;
  if (a.n < 2 || a.v[1].is_nil()) {
    res = std::log(x);
  } else {
    double base = check_num(S, a, 2, "log");
    if (base == 2.0) res = std::log2(x);
    else if (base == 10.0) res = std::log10(x);
    else res = std::log(x) / std::log(base);
  }
  r.push(Value::number(res));
}

void m_tointeger(State& S, Args a, Rets& r, Native&) {
  check_any(S, a, 1, "tointeger");
  std::int64_t n;
  if (a.v[0].is_number() || a.v[0].t == T_STR) {
    if (to_integer(a.v[0], &n)) {
      r.push(Value::integer(n));
      return;
    }
  }
  r.push(Value());
}

void m_type(State& S, Args a, Rets& r, Native&) {
  check_any(S, a, 1, "type");
  if (a.v[0].t == T_INT) r.push(S.strv("integer"));
  else if (a.v[0].t == T_FLT) r.push(S.strv("float"));
  else r.push(Value());
}

// math.max and math.min compare their arguments with `<` as Lua 5.4's do (lua_compare): any values that `<` orders, strings and
// values with an __lt metamethod included, and the result is the argument itself. Two that are not ordered (a nan) keep the first.
// Two values that `<` does not order are an error without a position, as an error raised inside a C function is in Lua.
bool arg_less(State& S, const Value& a, const Value& b) {
  if (!(a.is_number() && b.is_number()) && !(a.t == T_STR && b.t == T_STR) && tm_value(S, a, TM_LT).is_nil() && tm_value(S, b, TM_LT).is_nil()) {
    const char* t1 = State::type_name(a);
    const char* t2 = State::type_name(b);
    S.error(S.strv(std::strcmp(t1, t2) == 0 ? std::string("attempt to compare two ") + t1 + " values"
                                             : std::string("attempt to compare ") + t1 + " with " + t2));
  }
  return less_slow(S, a, b);
}
void m_max(State& S, Args a, Rets& r, Native&) {
  if (a.n < 1) S.arg_error(1, "max", "value expected");
  int best = 0;
  for (int i = 1; i < a.n; ++i)
    if (arg_less(S, a.v[best], a.v[i])) best = i;
  r.push(a.v[best]);
}
void m_min(State& S, Args a, Rets& r, Native&) {
  if (a.n < 1) S.arg_error(1, "min", "value expected");
  int best = 0;
  for (int i = 1; i < a.n; ++i)
    if (arg_less(S, a.v[i], a.v[best])) best = i;
  r.push(a.v[best]);
}
void m_ult(State& S, Args a, Rets& r, Native&) {
  std::int64_t x = check_int(S, a, 1, "ult");  // one check per statement: the order of the operands of `<` is not specified
  std::int64_t y = check_int(S, a, 2, "ult");
  r.push(Value::boolean(static_cast<std::uint64_t>(x) < static_cast<std::uint64_t>(y)));
}

// xoshiro256** exactly as Lua 5.4 does it, so that a seeded sequence equals Lua's.
std::uint64_t g_rand_state[4];

std::uint64_t rotl64(std::uint64_t x, int n) { return (x << n) | (x >> (64 - n)); }

std::uint64_t next_rand(std::uint64_t* state) {
  std::uint64_t state0 = state[0];
  std::uint64_t state1 = state[1];
  std::uint64_t state2 = state[2] ^ state0;
  std::uint64_t state3 = state[3] ^ state1;
  std::uint64_t res = rotl64(state1 * 5, 7) * 9;
  state[0] = state0 ^ state3;
  state[1] = state1 ^ state2;
  state[2] = state2 ^ (state1 << 17);
  state[3] = rotl64(state3, 45);
  return res;
}

void set_seed(std::uint64_t* state, std::uint64_t n1, std::uint64_t n2) {
  state[0] = n1;
  state[1] = 0xff;
  state[2] = n2;
  state[3] = 0;
  for (int i = 0; i < 16; i++) next_rand(state);
}

std::uint64_t project(std::uint64_t ran, std::uint64_t n, std::uint64_t* state) {
  if ((n & (n + 1)) == 0) return ran & n;
  std::uint64_t lim = n;
  lim |= (lim >> 1);
  lim |= (lim >> 2);
  lim |= (lim >> 4);
  lim |= (lim >> 8);
  lim |= (lim >> 16);
  lim |= (lim >> 32);
  while ((ran &= lim) > n) ran = next_rand(state);
  return ran;
}

void m_random(State& S, Args a, Rets& r, Native&) {
  std::int64_t low, up;
  std::uint64_t rv = next_rand(g_rand_state);
  switch (a.n) {
    case 0: r.push(Value::number(static_cast<double>(rv >> 11) * (0.5 / static_cast<double>(1ull << 52)))); return;
    case 1:
      low = 1;
      up = check_int(S, a, 1, "random");
      if (up == 0) {
        r.push(Value::integer(static_cast<std::int64_t>(rv)));
        return;
      }
      break;
    case 2:
      low = check_int(S, a, 1, "random");
      up = check_int(S, a, 2, "random");
      break;
    default: S.rt_error("wrong number of arguments");
  }
  if (low > up) S.arg_error(1, "random", "interval is empty");
  std::uint64_t p = project(rv, static_cast<std::uint64_t>(up) - static_cast<std::uint64_t>(low), g_rand_state);
  r.push(Value::integer(static_cast<std::int64_t>(p + static_cast<std::uint64_t>(low))));
}

void m_randomseed(State& S, Args a, Rets& r, Native&) {
  std::uint64_t n1, n2;
  if (a.n == 0) {
    n1 = static_cast<std::uint64_t>(std::time(nullptr));
    n2 = reinterpret_cast<std::uintptr_t>(&S);
  } else {
    n1 = static_cast<std::uint64_t>(check_int(S, a, 1, "randomseed"));
    n2 = static_cast<std::uint64_t>(opt_int(S, a, 2, "randomseed", 0));
  }
  set_seed(g_rand_state, n1, n2);
  r.push(Value::integer(static_cast<std::int64_t>(n1)));
  r.push(Value::integer(static_cast<std::int64_t>(n2)));
}

}  // namespace

// The library function a native value is, for the tiers (a call of a field bound at load, State::bind_globals, or of a local, upvalue
// or global that holds the function): a MathOp, MO_NONE for anything else.
int native_math_op(const Value& v) {
  if (!v.is_native()) return MO_NONE;
  NativeFn fn = v.native()->fn;
  static const struct {
    NativeFn fn;
    int op;
  } ops[] = {{m_sqrt, MO_SQRT},   {m_abs, MO_ABS},   {m_floor, MO_FLOOR}, {m_ceil, MO_CEIL}, {m_min, MO_MIN}, {m_max, MO_MAX},
             {m_fmod, MO_FMOD},   {m_sin, MO_SIN},   {m_cos, MO_COS},     {m_tan, MO_TAN},   {m_asin, MO_ASIN}, {m_acos, MO_ACOS},
             {m_atan, MO_ATAN},   {m_exp, MO_EXP},   {m_log, MO_LOG},     {m_tointeger, MO_TOINTEGER}, {m_ult, MO_ULT}};
  for (const auto& o : ops)
    if (o.fn == fn) return o.op;
  return MO_NONE;
}
const char* math_op_name(int op) {
  static const char* const names[] = {"?", "sqrt", "abs", "floor", "ceil", "min", "max", "fmod", "sin", "cos", "tan", "asin", "acos", "atan",
                                      "exp", "log", "tointeger", "ult"};
  return op > 0 && op <= MO_ULT ? names[op] : "?";
}

// ---- opening ----------------------------------------------------------------------------------------------------------
void open_base(State& S) {
  Table* g = S.globals;
  g->set_str(S, S.str("_G"), Value::table(g));
  g->set_str(S, S.str("_VERSION"), S.strv("Lua 5.4"));
  register_function(S, g, "", "print", b_print);
  register_function(S, g, "", "type", b_type);
  register_function(S, g, "", "tostring", b_tostring);
  register_function(S, g, "", "tonumber", b_tonumber);
  register_function(S, g, "", "ipairs", b_ipairs);
  register_function(S, g, "", "pairs", b_pairs);
  register_function(S, g, "", "rawget", b_rawget);
  register_function(S, g, "", "rawset", b_rawset);
  register_function(S, g, "", "rawequal", b_rawequal);
  register_function(S, g, "", "rawlen", b_rawlen);
  register_function(S, g, "", "setmetatable", b_setmetatable);
  register_function(S, g, "", "getmetatable", b_getmetatable);
  register_function(S, g, "", "assert", b_assert);
  register_function(S, g, "", "error", b_error);
  register_function(S, g, "", "pcall", b_pcall);
  register_function(S, g, "", "xpcall", b_xpcall);
  register_function(S, g, "", "select", b_select);
  register_function(S, g, "", "collectgarbage", b_collectgarbage);
  register_function(S, g, "", "load", b_load);
  S.next_fn = S.new_native(b_next, "next");
  g->set_str(S, S.str("next"), Value::function(S.next_fn));
  S.ipairs_iter = S.new_native(b_ipairs_iter, "ipairs_iter");
  set_seed(g_rand_state, static_cast<std::uint64_t>(std::time(nullptr)), reinterpret_cast<std::uintptr_t>(&S));
}

void open_string(State& S) {
  Table* t = S.new_table();
  S.globals->set_str(S, S.str("string"), Value::table(t));
  register_function(S, t, "string.", "len", s_len);
  register_function(S, t, "string.", "sub", s_sub);
  register_function(S, t, "string.", "upper", s_upper);
  register_function(S, t, "string.", "lower", s_lower);
  register_function(S, t, "string.", "reverse", s_reverse);
  register_function(S, t, "string.", "rep", s_rep);
  register_function(S, t, "string.", "byte", s_byte);
  register_function(S, t, "string.", "char", s_char);
  register_function(S, t, "string.", "find", s_find);
  register_function(S, t, "string.", "match", s_match);
  register_function(S, t, "string.", "gmatch", s_gmatch);
  register_function(S, t, "string.", "gsub", s_gsub);
  register_function(S, t, "string.", "format", s_format);
  Table* meta = S.new_table();
  meta->set_str(S, tm_string(S, TM_INDEX), Value::table(t));
  S.string_meta = meta;
}

void open_table(State& S) {
  Table* t = S.new_table();
  S.globals->set_str(S, S.str("table"), Value::table(t));
  register_function(S, t, "table.", "insert", t_insert);
  register_function(S, t, "table.", "remove", t_remove);
  register_function(S, t, "table.", "concat", t_concat);
  register_function(S, t, "table.", "unpack", t_unpack);
  register_function(S, t, "table.", "pack", t_pack);
  register_function(S, t, "table.", "move", t_move);
  register_function(S, t, "table.", "sort", t_sort);
}

namespace {

// ---- LuaJIT's extension libraries (State::ext_syntax, docs/notes/luajit.md) ---------------------------------------------------
// `bit` as LuaJIT 2.1 has it for numbers: every operation is on 32-bit integers and gives a signed 32-bit result, a shift count is
// taken modulo 32. An argument is converted as LuaJIT's lj_num2bit does: a float is rounded to the nearest integer (ties to even) and
// taken modulo 2^32 (the 2^52 + 2^51 trick, done the same way here), an integer is taken modulo 2^32.
std::int32_t check_bit(State& S, Args a, int i, const char* fname) {
  Value n;
  if (i > a.n || !to_number(a.v[i - 1], &n)) type_err(S, a, i, fname, "number");
  if (n.t == T_INT) return static_cast<std::int32_t>(static_cast<std::uint32_t>(n.i));
  volatile double t = n.d + 6755399441055744.0;  // volatile: keep the rounding of the addition
  double td = t;
  std::uint64_t bits;
  std::memcpy(&bits, &td, sizeof bits);
  return static_cast<std::int32_t>(static_cast<std::uint32_t>(bits));
}
inline Value bitv(std::uint32_t x) { return Value::integer(static_cast<std::int32_t>(x)); }

void b_tobit(State& S, Args a, Rets& r, Native&) { r.push(Value::integer(check_bit(S, a, 1, "tobit"))); }
void b_bnot(State& S, Args a, Rets& r, Native&) { r.push(bitv(~static_cast<std::uint32_t>(check_bit(S, a, 1, "bnot")))); }
void b_bswap(State& S, Args a, Rets& r, Native&) {
  std::uint32_t x = static_cast<std::uint32_t>(check_bit(S, a, 1, "bswap"));
  r.push(bitv((x >> 24) | ((x >> 8) & 0xff00u) | ((x << 8) & 0xff0000u) | (x << 24)));
}
template <int OP>  // 0 and, 1 or, 2 xor: of all the arguments (at least one)
void b_nary(State& S, Args a, Rets& r, Native&) {
  const char* name = OP == 0 ? "band" : OP == 1 ? "bor" : "bxor";
  std::uint32_t y = static_cast<std::uint32_t>(check_bit(S, a, 1, name));
  for (int i = 2; i <= a.n; ++i) {
    std::uint32_t x = static_cast<std::uint32_t>(check_bit(S, a, i, name));
    y = OP == 0 ? (y & x) : OP == 1 ? (y | x) : (y ^ x);
  }
  r.push(bitv(y));
}
template <int OP>  // 0 lshift, 1 rshift, 2 arshift, 3 rol, 4 ror
void b_shift(State& S, Args a, Rets& r, Native&) {
  static const char* const names[] = {"lshift", "rshift", "arshift", "rol", "ror"};
  std::uint32_t x = static_cast<std::uint32_t>(check_bit(S, a, 1, names[OP]));
  unsigned c = static_cast<std::uint32_t>(check_bit(S, a, 2, names[OP])) & 31u;
  std::uint32_t v;
  switch (OP) {
    case 0: v = x << c; break;
    case 1: v = x >> c; break;
    case 2: v = static_cast<std::uint32_t>(static_cast<std::int32_t>(x) >> c); break;
    case 3: v = c ? (x << c) | (x >> (32 - c)) : x; break;
    default: v = c ? (x >> c) | (x << (32 - c)) : x; break;
  }
  r.push(bitv(v));
}
// bit.tohex(x [, n]): |n| hex digits (8 by default) of the 32 bits of x, upper case for a negative n.
void b_tohex(State& S, Args a, Rets& r, Native&) {
  std::uint32_t b = static_cast<std::uint32_t>(check_bit(S, a, 1, "tohex"));
  std::int32_t n = a.n >= 2 ? check_bit(S, a, 2, "tohex") : 8;
  const char* digits = "0123456789abcdef";
  std::uint32_t un = static_cast<std::uint32_t>(n);
  if (n < 0) {
    un = ~un + 1u;
    digits = "0123456789ABCDEF";
  }
  if (un > 254) un = 254;
  if (un < 8) b &= (1u << (4 * un)) - 1u;
  std::string out;
  for (std::uint32_t k = 0; k < un || b; ++k) {  // (b is below 2^(4*un) when un < 8, so this is un digits, zero padded)
    out.insert(out.begin(), digits[b & 15u]);
    b >>= 4;
  }
  r.push(Value::str(S.str(out)));
}

// table.new(narr, nhash): an empty table with room for NARR array items and NHASH other keys (LuaJIT's `require("table.new")`).
void t_new(State& S, Args a, Rets& r, Native&) {
  std::int64_t na = check_int(S, a, 1, "new"), nh = check_int(S, a, 2, "new");
  auto clip = [](std::int64_t v) { return static_cast<std::uint32_t>(v < 0 ? 0 : v > (1 << 26) ? (1 << 26) : v); };
  r.push(Value::table(S.new_table(clip(na), clip(nh))));
}
// table.clear(t): removes every key and keeps the room the table has (LuaJIT's `require("table.clear")`). The metatable stays.
void t_clear(State& S, Args a, Rets& r, Native&) {
  (void)r;
  Table* t = check_table(S, a, 1, "clear");
  for (std::uint32_t i = 0; i < t->asize; ++i) t->arr[i] = Value();
  for (std::uint32_t i = 0; i < t->hcap; ++i) t->nodes[i].val = Value();  // dead keys, as a removal leaves them
  count_bytes(0, sizeof(Value) * (static_cast<std::size_t>(t->asize) + t->hcap));
  t->absent = 0;
}

}  // namespace

void open_luajit(State& S) {
  Table* b = S.new_table();
  S.globals->set_str(S, S.str("bit"), Value::table(b));
  register_function(S, b, "bit.", "tobit", b_tobit);
  register_function(S, b, "bit.", "tohex", b_tohex);
  register_function(S, b, "bit.", "bnot", b_bnot);
  register_function(S, b, "bit.", "band", b_nary<0>);
  register_function(S, b, "bit.", "bor", b_nary<1>);
  register_function(S, b, "bit.", "bxor", b_nary<2>);
  register_function(S, b, "bit.", "lshift", b_shift<0>);
  register_function(S, b, "bit.", "rshift", b_shift<1>);
  register_function(S, b, "bit.", "arshift", b_shift<2>);
  register_function(S, b, "bit.", "rol", b_shift<3>);
  register_function(S, b, "bit.", "ror", b_shift<4>);
  register_function(S, b, "bit.", "bswap", b_bswap);
  Value tv = S.globals->get_str(S.str("table"));
  if (tv.t == T_TAB) {
    register_function(S, tv.tab(), "table.", "new", t_new);
    register_function(S, tv.tab(), "table.", "clear", t_clear);
  }
}

void open_math(State& S) {
  Table* t = S.new_table();
  S.globals->set_str(S, S.str("math"), Value::table(t));
  register_function(S, t, "math.", "floor", m_floor);
  register_function(S, t, "math.", "ceil", m_ceil);
  register_function(S, t, "math.", "abs", m_abs);
  register_function(S, t, "math.", "fmod", m_fmod);
  register_function(S, t, "math.", "modf", m_modf);
  register_function(S, t, "math.", "sqrt", m_sqrt);
  register_function(S, t, "math.", "sin", m_sin);
  register_function(S, t, "math.", "cos", m_cos);
  register_function(S, t, "math.", "tan", m_tan);
  register_function(S, t, "math.", "asin", m_asin);
  register_function(S, t, "math.", "acos", m_acos);
  register_function(S, t, "math.", "atan", m_atan);
  register_function(S, t, "math.", "exp", m_exp);
  register_function(S, t, "math.", "log", m_log);
  register_function(S, t, "math.", "tointeger", m_tointeger);
  register_function(S, t, "math.", "type", m_type);
  register_function(S, t, "math.", "max", m_max);
  register_function(S, t, "math.", "min", m_min);
  register_function(S, t, "math.", "ult", m_ult);
  register_function(S, t, "math.", "random", m_random);
  register_function(S, t, "math.", "randomseed", m_randomseed);
  t->set_str(S, S.str("pi"), Value::number(3.141592653589793238462643383279502884));
  t->set_str(S, S.str("huge"), Value::number(HUGE_VAL));
  t->set_str(S, S.str("maxinteger"), Value::integer(INT64_MAX));
  t->set_str(S, S.str("mininteger"), Value::integer(INT64_MIN));
}

// ---- ffi --------------------------------------------------------------------------------------------------------------
namespace {

namespace cdef = nfcffi::cdef;

struct FfiFn {  // one C function: the native's data
  std::shared_ptr<cdef::Lib> lib;
  cdef::Proto proto;
  void* addr;
};
struct FfiState {
  cdef::Decls decls;
  std::deque<std::shared_ptr<cdef::Lib>> libs;  // [0] is the program (RTLD_DEFAULT); a native points at its entry
  std::vector<std::unique_ptr<FfiFn>> fns;
};
FfiState& ffi_of(State& S) { return *static_cast<FfiState*>(S.ffi_state.get()); }

const char kFfiBufKey = 0;

// ffi.buffer(n): bytes a script owns, for C to fill. buf:size(), buf:address(), buf:string([n]), buf:get(i), buf:set(i, byte).
struct FfiBuf : HostObject {
  std::vector<unsigned char> bytes;
  FfiBuf() {}  // user-provided: new FfiBuf() then skips the zero-initialization that Path B cannot emit here
  const void* type_key() const override { return &kFfiBufKey; }
  HostMember* member(State& S, String* name) override;
  std::string describe() const override { return "ffi buffer"; }
};
FfiBuf* as_buf(const Value& v) {
  if (v.t != T_HOST) return nullptr;
  HostObject* h = v.hostobj();
  return h->type_key() == &kFfiBufKey ? static_cast<FfiBuf*>(h) : nullptr;
}

using BufFn = void (*)(State& S, FfiBuf* b, Args a, Rets& r);
void buf_method_native(State& S, Args a, Rets& r, Native& self);
struct BufMethod : HostMember {
  BufFn fn;
  const char* name;
  BufMethod(BufFn f, const char* n) : fn(f), name(n) { is_method = true; }
  Value get(State& S, HostObject*) override { return Value::function(S.new_native(buf_method_native, name, this)); }
  void set(State& S, HostObject*, const Value&) override { S.rt_error(std::string("cannot assign to ") + name); }
  void call(State& S, HostObject* self, Args a, Rets& r) override { fn(S, static_cast<FfiBuf*>(self), a, r); }
};
void buf_method_native(State& S, Args a, Rets& r, Native& self) {  // buf.size(buf): the receiver first
  BufMethod* m = static_cast<BufMethod*>(self.data);
  FfiBuf* b = a.n > 0 ? as_buf(a.v[0]) : nullptr;
  if (!b) S.rt_error(std::string("bad self for ") + m->name + " (an ffi buffer expected)");
  Args rest;
  rest.v = a.v + 1;
  rest.n = a.n - 1;
  m->fn(S, b, rest, r);
}
std::size_t buf_index(State& S, FfiBuf* b, const Value& v, const char* fname) {
  if (v.t != T_INT && !(v.t == T_FLT && v.d == static_cast<double>(static_cast<std::int64_t>(v.d))))
    S.rt_error(std::string("bad argument #1 to '") + fname + "' (number has no integer representation)");
  std::int64_t i = v.t == T_INT ? v.i : static_cast<std::int64_t>(v.d);
  if (i < 0 || static_cast<std::uint64_t>(i) >= b->bytes.size())
    S.rt_error(std::string(fname) + ": index " + std::to_string(i) + " out of range (size " + std::to_string(b->bytes.size()) + ")");
  return static_cast<std::size_t>(i);
}
HostMember* FfiBuf::member(State&, String* name) {
  static std::map<std::string, std::unique_ptr<BufMethod>> members = [] {
    std::map<std::string, std::unique_ptr<BufMethod>> m;
    m["size"].reset(new BufMethod([](State&, FfiBuf* b, Args, Rets& r) {
      r.push(Value::integer(static_cast<std::int64_t>(b->bytes.size())));
    }, "size"));
    m["address"].reset(new BufMethod([](State&, FfiBuf* b, Args, Rets& r) {
      r.push(Value::integer(static_cast<std::int64_t>(reinterpret_cast<std::intptr_t>(b->bytes.data()))));
    }, "address"));
    m["get"].reset(new BufMethod([](State& S, FfiBuf* b, Args a, Rets& r) {
      std::size_t i = buf_index(S, b, a[0], "get");
      count_bytes(1, 0);
      r.push(Value::integer(b->bytes[i]));
    }, "get"));
    m["set"].reset(new BufMethod([](State& S, FfiBuf* b, Args a, Rets&) {
      std::size_t i = buf_index(S, b, a[0], "set");
      if (a[1].t != T_INT) S.rt_error("set: the byte must be an integer");
      count_bytes(0, 1);
      b->bytes[i] = static_cast<unsigned char>(a[1].i);
    }, "set"));
    m["string"].reset(new BufMethod([](State& S, FfiBuf* b, Args a, Rets& r) {
      std::size_t len = 0;
      if (a[0].is_nil()) {
        while (len < b->bytes.size() && b->bytes[len]) ++len;
      } else {
        if (a[0].t != T_INT || a[0].i < 0 || static_cast<std::uint64_t>(a[0].i) > b->bytes.size()) S.rt_error("string: length out of range");
        len = static_cast<std::size_t>(a[0].i);
      }
      count_bytes(len, len);
      r.push(S.strv(std::string_view(reinterpret_cast<const char*>(b->bytes.data()), len)));
    }, "string"));
    return m;
  }();
  auto it = members.find(std::string(name->view()));
  return it == members.end() ? nullptr : it->second.get();
}

// A C function: converts the arguments by the declared parameter types, calls, converts the result.
void ffi_call_native(State& S, Args a, Rets& r, Native& self) {
  FfiFn* f = static_cast<FfiFn*>(self.data);
  const cdef::Proto& p = f->proto;
  if (static_cast<std::size_t>(a.n) < p.params.size() || (!p.variadic && static_cast<std::size_t>(a.n) > p.params.size()))
    S.rt_error("ffi: " + p.name + " takes " + std::to_string(p.params.size()) + (p.variadic ? " or more" : "") + " arguments, got " +
               std::to_string(a.n));
  std::string err;
  cdef::Result res;
  {
    std::vector<std::string> strings;  // C strings for the call
    strings.reserve(static_cast<std::size_t>(a.n));
    try {
      cdef::Call call(p);
      for (int k = 0; k < a.n && err.empty(); ++k) {
        const Value& v = a.v[k];
        const cdef::Type* t = call.next_type();
        bool ptr = t && t->is_pointer();
        auto bad = [&](const char* what) {
          err = "bad argument #" + std::to_string(k + 1) + " to '" + p.name + "' (" + what + ", got " + State::type_name(v) + ")";
        };
        if (v.is_nil()) {
          if (t && !ptr) bad("number expected");
          else call.pointer(nullptr);
        } else if (v.t == T_FALSE || v.t == T_TRUE) {
          if (ptr) bad("pointer expected");
          else call.integer(v.t == T_TRUE);
        } else if (v.t == T_INT) {
          if (ptr) call.pointer(reinterpret_cast<const void*>(static_cast<std::intptr_t>(v.i)));
          else call.integer(v.i);
        } else if (v.t == T_FLT) {
          if (ptr) bad("pointer expected");
          else if (t && !t->is_float()) {
            if (v.d != static_cast<double>(static_cast<std::int64_t>(v.d))) bad("number has no integer representation");
            else call.integer(static_cast<std::int64_t>(v.d));
          } else {
            call.number(v.d);
          }
        } else if (v.t == T_STR) {
          if (t && !ptr) bad("number expected");
          else {
            count_bytes(v.s()->len, 0);
            strings.emplace_back(v.s()->view());
            call.pointer(strings.back().c_str());
          }
        } else if (FfiBuf* b = as_buf(v)) {
          if (t && !ptr) bad("number expected");
          else call.pointer(b->bytes.data());
        } else {
          bad(ptr ? "pointer expected" : "number expected");
        }
      }
      if (err.empty()) res = call.invoke(f->addr);
    } catch (const cdef::Error& e) {
      err = e.what();
    }
  }
  if (!err.empty()) S.rt_error(err);
  switch (p.ret.kind) {
    case cdef::Type::Void: break;
    case cdef::Type::Bool: r.push(Value::boolean(res.i != 0)); break;
    case cdef::Type::Float: r.push(Value::number(res.f)); break;
    case cdef::Type::Double: r.push(Value::number(res.d)); break;
    case cdef::Type::Str: {
      if (!res.p) {
        r.push(Value());
        break;
      }
      std::string_view text = static_cast<const char*>(res.p);
      count_bytes(text.size(), text.size());
      r.push(S.strv(text));
      break;
    }
    case cdef::Type::Ptr:
      r.push(res.p ? Value::integer(static_cast<std::int64_t>(reinterpret_cast<std::intptr_t>(res.p))) : Value());
      break;
    default: r.push(Value::integer(res.i)); break;  // a uint64_t past 2^63 wraps, as in LuaJIT's 64-bit integers
  }
}

// The __index of ffi.C and of a library namespace: the declared function NAME, kept in the namespace for the next lookups.
void ffi_ns_index(State& S, Args a, Rets& r, Native& self) {
  std::shared_ptr<cdef::Lib>& lib = *static_cast<std::shared_ptr<cdef::Lib>*>(self.data);
  if (a[1].t != T_STR) S.rt_error("ffi: a function name must be a string");
  std::string name(a[1].s()->view());
  FfiState& st = ffi_of(S);
  const cdef::Proto* p = st.decls.find(name);
  if (!p) S.rt_error("ffi: '" + name + "' is not declared (ffi.cdef)");
  void* addr = lib->find(name);
  if (!addr) S.rt_error("ffi: missing symbol '" + name + "' in " + lib->name());
  st.fns.emplace_back(new FfiFn{lib, *p, addr});
  Value fn = Value::function(S.new_native(ffi_call_native, S.keep_name("ffi." + lib->name() + "." + name), st.fns.back().get()));
  Table* t = a[0].tab();
  t->set_str(S, a[1].s(), fn);
  r.push(fn);
}

Value ffi_namespace(State& S, const std::shared_ptr<cdef::Lib>& lib) {
  FfiState& st = ffi_of(S);
  st.libs.push_back(lib);
  Table* t = S.new_table();
  Value tv = Value::table(t);
  Table* mt = S.new_table();
  t->meta = mt;
  mt->set_str(S, S.str("__index"), Value::function(S.new_native(ffi_ns_index, "ffi.index", &st.libs.back())));
  return tv;
}

void ffi_cdef(State& S, Args a, Rets&, Native&) {
  String* text = check_str(S, a, 1, "cdef");
  try {
    ffi_of(S).decls.cdef(text->view());
  } catch (const cdef::Error& e) {
    S.rt_error(e.what());
  }
}
void ffi_load(State& S, Args a, Rets& r, Native&) {
  String* name = check_str(S, a, 1, "load");
  std::shared_ptr<cdef::Lib> lib;
  try {
    lib = std::make_shared<cdef::Lib>(std::string(name->view()));
  } catch (const cdef::Error& e) {
    S.rt_error(e.what());
  }
  r.push(ffi_namespace(S, lib));
}
void ffi_string(State& S, Args a, Rets& r, Native&) {  // ffi.string(buffer or address [, len])
  const char* p = nullptr;
  if (FfiBuf* b = as_buf(a[0])) p = reinterpret_cast<const char*>(b->bytes.data());
  else if (a[0].t == T_INT) p = reinterpret_cast<const char*>(static_cast<std::intptr_t>(a[0].i));
  else if (!a[0].is_nil()) S.arg_error(1, "string", "address or buffer expected");
  if (!p) S.rt_error("ffi.string: a NULL pointer");
  std::string_view text;
  if (a[1].is_nil()) {
    text = p;
  } else {
    std::int64_t n = check_int(S, a, 2, "string");
    if (n < 0) S.rt_error("ffi.string: negative length");
    text = std::string_view(p, static_cast<std::size_t>(n));
  }
  count_bytes(text.size(), text.size());
  r.push(S.strv(text));
}
void ffi_buffer(State& S, Args a, Rets& r, Native&) {  // ffi.buffer(size) zeroed, or ffi.buffer(string) with a NUL after it
  FfiBuf* b = S.new_host<FfiBuf>();
  Value bv = Value::host(b);
  if (a[0].t == T_STR) {
    std::string_view s = a[0].s()->view();
    count_bytes(s.size(), s.size());
    b->bytes.assign(s.begin(), s.end());
    b->bytes.push_back(0);
  } else {
    std::int64_t n = check_int(S, a, 1, "buffer");
    if (n < 0 || n > (std::int64_t(1) << 32)) S.rt_error("ffi.buffer: size out of range");
    b->bytes.assign(static_cast<std::size_t>(n), 0);
  }
  S.host_bytes(b, b->bytes.size());
  r.push(bv);
}

}  // namespace

void open_ffi(State& S) {
  S.ffi_state = std::make_shared<FfiState>();
  Table* f = S.new_table();
  S.globals->set_str(S, S.str("ffi"), Value::table(f));
  register_function(S, f, "ffi.", "cdef", ffi_cdef);
  register_function(S, f, "ffi.", "load", ffi_load);
  register_function(S, f, "ffi.", "string", ffi_string);
  register_function(S, f, "ffi.", "buffer", ffi_buffer);
  f->set_str(S, S.str("C"), ffi_namespace(S, std::make_shared<cdef::Lib>()));
  f->set_str(S, S.str("os"), S.strv("Linux"));
  f->set_str(S, S.str("arch"), S.strv("x64"));
}

// ---- Lua 5.1 (State::lua51, docs/notes/ast.md, "Lua 5.1") --------------------------------------------------------------
namespace {

// loadstring(s [, name]): load, for a string.
void b_loadstring(State& S, Args a, Rets& r, Native& self) {
  Args two = {a.v, a.n > 2 ? 2 : a.n};
  b_load(S, two, r, self);
}

void t_getn(State& S, Args a, Rets& r, Native&) { r.push(Value::integer(check_table(S, a, 1, "getn")->length())); }

void t_maxn(State& S, Args a, Rets& r, Native&) {
  Table* t = check_table(S, a, 1, "maxn");
  double m = 0;
  for (std::uint32_t i = 0; i < t->asize; ++i)
    if (!t->arr[i].is_nil()) m = i + 1.0;
  for (std::uint32_t i = 0; i < t->hcap; ++i) {
    const auto& n = t->nodes[i];
    if (n.val.is_nil() || !n.key.is_number()) continue;
    double k = n.key.t == T_INT ? static_cast<double>(n.key.i) : n.key.d;
    if (k > m) m = k;
  }
  r.push(Value::number(m));
}

void t_foreachi(State& S, Args a, Rets& r, Native&) {
  std::int64_t n = check_table(S, a, 1, "foreachi")->length();
  if (a.n < 2 || a.v[1].t != T_FUN) type_err(S, a, 2, "foreachi", "function");
  for (std::int64_t i = 1; i <= n; ++i) {
    Value args[2] = {Value::integer(i), geti(S, a.v[0], i)};
    Rets res;
    S.call(a.v[1], args, 2, res);
    if (!res.first().is_nil()) {
      r.push(res.first());
      return;
    }
  }
}

void m_pow(State& S, Args a, Rets& r, Native&) {
  double x = check_num(S, a, 1, "pow"), y = check_num(S, a, 2, "pow");
  r.push(Value::number(std::pow(x, y)));
}
void m_log10(State& S, Args a, Rets& r, Native&) { r.push(Value::number(std::log10(check_num(S, a, 1, "log10")))); }
void m_sinh(State& S, Args a, Rets& r, Native&) { r.push(Value::number(std::sinh(check_num(S, a, 1, "sinh")))); }
void m_cosh(State& S, Args a, Rets& r, Native&) { r.push(Value::number(std::cosh(check_num(S, a, 1, "cosh")))); }
void m_tanh(State& S, Args a, Rets& r, Native&) { r.push(Value::number(std::tanh(check_num(S, a, 1, "tanh")))); }
void m_atan2(State& S, Args a, Rets& r, Native&) {
  double y = check_num(S, a, 1, "atan2"), x = check_num(S, a, 2, "atan2");
  r.push(Value::number(std::atan2(y, x)));
}
void m_deg(State& S, Args a, Rets& r, Native&) { r.push(Value::number(check_num(S, a, 1, "deg") / (3.14159265358979323846 / 180.0))); }
void m_rad(State& S, Args a, Rets& r, Native&) { r.push(Value::number(check_num(S, a, 1, "rad") * (3.14159265358979323846 / 180.0))); }
void m_ldexp(State& S, Args a, Rets& r, Native&) {
  double x = check_num(S, a, 1, "ldexp");
  std::int64_t e = check_int(S, a, 2, "ldexp");
  r.push(Value::number(std::ldexp(x, static_cast<int>(e < -10000 ? -10000 : e > 10000 ? 10000 : e))));
}
void m_frexp(State& S, Args a, Rets& r, Native&) {
  int e = 0;
  r.push(Value::number(std::frexp(check_num(S, a, 1, "frexp"), &e)));
  r.push(Value::integer(e));
}

void open_lua51(State& S) {
  Table* g = S.globals;
  Table* s = g->get_str(S.str("string")).tab();
  Table* t = g->get_str(S.str("table")).tab();
  Table* m = g->get_str(S.str("math")).tab();
  g->set_str(S, S.str("_VERSION"), S.strv("Lua 5.1"));
  register_function(S, g, "", "unpack", t_unpack);
  register_function(S, g, "", "loadstring", b_loadstring);
  register_function(S, s, "string.", "gfind", s_gmatch);
  register_function(S, t, "table.", "getn", t_getn);
  register_function(S, t, "table.", "maxn", t_maxn);
  register_function(S, t, "table.", "foreachi", t_foreachi);
  register_function(S, m, "math.", "mod", m_fmod);
  register_function(S, m, "math.", "pow", m_pow);
  register_function(S, m, "math.", "log10", m_log10);
  register_function(S, m, "math.", "sinh", m_sinh);
  register_function(S, m, "math.", "cosh", m_cosh);
  register_function(S, m, "math.", "tanh", m_tanh);
  register_function(S, m, "math.", "atan2", m_atan2);
  register_function(S, m, "math.", "deg", m_deg);
  register_function(S, m, "math.", "rad", m_rad);
  register_function(S, m, "math.", "ldexp", m_ldexp);
  register_function(S, m, "math.", "frexp", m_frexp);
  // written in Lua, as `next`'s state is the loop's
  std::string err;
  Closure* c = S.load(
      "local next = next "
      "return function(t, f) for k, v in next, t do local r = f(k, v) if r ~= nil then return r end end end",
      "foreach", &err);
  Rets out;
  S.call(Value::function(c), nullptr, 0, out);
  t->set_str(S, S.str("foreach"), out.first());
}

}  // namespace

void State::open_libs() {
  open_base(*this);
  open_string(*this);
  open_table(*this);
  open_math(*this);
  if (lua51) open_lua51(*this);
  if (ext_syntax) open_luajit(*this);  // bit, table.new, table.clear (docs/notes/luajit.md)
  if (allow_ffi) open_ffi(*this);      // ffi (docs/notes/luajit.md, "ffi")
}

}  // namespace nfcast
