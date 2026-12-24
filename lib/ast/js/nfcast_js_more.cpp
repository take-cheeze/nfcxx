// nfcast-js: Reflect, the symbol registry and the well-known symbols, the URI functions (docs/notes/nfcast-js.md).
#include "nfcast_js_impl.hpp"

namespace nfcast {
namespace js {

#define FN(name) static NRes name(State& S, const CallArgs& a, void* data)
#define TRY(x) \
  do {         \
    if (!(x)) return NRes::err(); \
  } while (0)

static void* num(std::intptr_t n) { return reinterpret_cast<void*>(n); }
static int which(void* data) { return static_cast<int>(reinterpret_cast<std::intptr_t>(data)); }

static bool target(StateImpl& I, const CallArgs& a, Object*& o, const char* fn) {
  if (a[0].t != T_OBJ) return I.throw_type("Reflect.%s called on non-object", fn);
  o = as_obj(a[0]);
  return true;
}

// ---- Reflect ----

FN(reflect_apply) {
  StateImpl& I = *S.I;
  if (!I.is_callable(a[0])) return S.error("TypeError", "Reflect.apply: the target is not callable");
  if (a[2].t != T_OBJ) return S.error("TypeError", "CreateListFromArrayLike called on non-object");
  std::vector<Value> args;
  Value lv, r;
  double len;
  TRY(I.get(a[2], I.a_length, lv));
  TRY(I.to_integer(lv, len));
  for (double i = 0; i < len; i++) {
    Value e;
    TRY(I.get_prop(a[2], I.key_index(static_cast<std::uint32_t>(i)), e) >= 0);
    args.push_back(e);
  }
  TRY(I.call(a[0], a[1], args.data(), static_cast<int>(args.size()), r));
  return NRes::ret(r);
}

bool is_constructor(StateImpl& I, Value v) {
  if (!I.is_callable(v)) return false;
  Function* f = static_cast<Function*>(as_obj(v));
  while (f->fkind == F_BOUND) f = f->target;
  return f->fkind == F_NATIVE ? f->ctor : f->fkind != F_ARROW && f->fkind != F_METHOD && !(f->code && (f->code->is_generator || f->code->is_async));
}

// The prelude's isConstructor(x).
NRes is_constructor_fn(State& S, const CallArgs& a, void*) { return NRes::ret(Value::boolean(is_constructor(*S.I, a[0]))); }

FN(reflect_construct) {
  StateImpl& I = *S.I;
  Value nt = a.argc > 2 ? a.argv[2] : a[0];
  if (!is_constructor(I, a[0])) return S.error("TypeError", "Reflect.construct: the target is not a constructor");
  if (!is_constructor(I, nt)) return S.error("TypeError", "Reflect.construct: newTarget is not a constructor");
  if (a[1].t != T_OBJ) return S.error("TypeError", "CreateListFromArrayLike called on non-object");
  std::vector<Value> args;
  Value lv, r;
  double len;
  TRY(I.get(a[1], I.a_length, lv));
  TRY(I.to_integer(lv, len));
  for (double i = 0; i < len; i++) {
    Value e;
    TRY(I.get_prop(a[1], I.key_index(static_cast<std::uint32_t>(i)), e) >= 0);
    args.push_back(e);
  }
  TRY(I.construct(a[0], args.data(), static_cast<int>(args.size()), r, nt));
  return NRes::ret(r);
}

FN(reflect_defineProperty) {
  StateImpl& I = *S.I;
  Object* o = nullptr;
  Key k;
  bool rejected;
  TRY(target(I, a, o, "defineProperty"));
  TRY(I.to_key(a[1], k));
  TRY(define_from_desc(I, o, k, a[2], &rejected));
  return NRes::ret(Value::boolean(!rejected));
}

FN(reflect_deleteProperty) {
  StateImpl& I = *S.I;
  Object* o = nullptr;
  Key k;
  bool ok;
  TRY(target(I, a, o, "deleteProperty"));
  TRY(I.to_key(a[1], k));
  TRY(I.delete_prop(o, k, ok));
  return NRes::ret(Value::boolean(ok));
}

FN(reflect_get) {
  StateImpl& I = *S.I;
  Object* o = nullptr;
  Key k;
  Value r;
  TRY(target(I, a, o, "get"));
  TRY(I.to_key(a[1], k));
  TRY(I.get_from(o, k, a.argc > 2 ? a.argv[2] : a[0], r) >= 0);
  return NRes::ret(r);
}

FN(reflect_set) {
  StateImpl& I = *S.I;
  Object* o = nullptr;
  Key k;
  TRY(target(I, a, o, "set"));
  TRY(I.to_key(a[1], k));
  // Whether the write would be made is what Reflect.set returns: find out as strict code does, and turn the refusal
  // (the only TypeError put_prop raises by itself for an object) into false.
  Value v, cur;
  std::uint8_t fl = 0;
  Value recv = a.argc > 3 ? a.argv[3] : a[0];
  for (Object* p = o; p; p = p->proto) {
    if (p->cls == C_TYPEDARRAY && (k.is_index || I.ta_no_element(p, k))) {
      if (static_cast<TypedArrayObj*>(p)->buf->immutable) return NRes::ret(Value::boolean(false));
      bool valid = k.is_index && k.index < ta_length(p);
      if (recv.t == T_OBJ && as_obj(recv) == p) {
        TRY(ta_put_index(I, p, k.is_index ? k.index : 0xffffffffu, a[2]));
        return NRes::ret(Value::boolean(true));
      }
      if (!valid) return NRes::ret(Value::boolean(true));
    }
    if (p->is_proxy) {
      int r = I.px_set(p, k, a[2], a.argc > 3 ? a.argv[3] : a[0]);
      if (r < 0) return NRes::err();
      return NRes::ret(Value::boolean(r != 0));
    }
    int have = I.get_own(p, k, cur, &fl);
    if (!have) continue;
    if (have == 2) {
      Value fn = static_cast<Accessor*>(cur.p)->set, ignored, arg = a[2];
      if (!I.is_callable(fn)) return NRes::ret(Value::boolean(false));
      TRY(I.call(fn, a.argc > 3 ? a.argv[3] : a[0], &arg, 1, ignored));
      return NRes::ret(Value::boolean(true));
    }
    if (!(fl & P_WRITABLE)) return NRes::ret(Value::boolean(false));
    break;
  }
  if (recv.t != T_OBJ) return NRes::ret(Value::boolean(false));
  Object* r = as_obj(recv);
  int have = I.get_own(r, k, cur, &fl);
  if (have < 0) return NRes::err();
  if (have == 2 || (have == 1 && !(fl & P_WRITABLE))) return NRes::ret(Value::boolean(false));
  if (r->is_proxy) {  // the receiver's own defineProperty trap decides
    Object* d = I.new_object();
    I.add_prop(d, I.a_value, a[2], P_ALL);
    if (!have) {
      for (Str* name : {I.a_writable, I.a_enumerable, I.a_configurable}) I.add_prop(d, name, Value::boolean(true), P_ALL);
    }
    Value extra[2] = {I.key_value(k), ov(d)}, ok;
    TRY(I.px_call(r, "pxDefine", extra, 2, ok));
    return NRes::ret(Value::boolean(I.truthy(ok)));
  }
  if (r->cls == C_TYPEDARRAY && (k.is_index || I.ta_no_element(r, k))) {
    if (have) TRY(ta_put_index(I, r, k.index, a[2]));
    return NRes::ret(Value::boolean(have));
  }
  if (r->cls == C_ARRAY && !k.is_index && k.atom == I.a_length) {
    bool ok;
    TRY(I.set_array_length(static_cast<Array*>(r), a[2], ok));
    return NRes::ret(Value::boolean(ok));
  }
  if (!have && !r->extensible) return NRes::ret(Value::boolean(false));
  TRY(I.define_own(r, k, a[2], have ? fl : static_cast<std::uint8_t>(P_ALL)));
  return NRes::ret(Value::boolean(true));
}

FN(reflect_has) {
  StateImpl& I = *S.I;
  Object* o = nullptr;
  Key k;
  TRY(target(I, a, o, "has"));
  TRY(I.to_key(a[1], k));
  int has = I.has_prop3(o, k);
  if (has < 0) return NRes::err();
  return NRes::ret(Value::boolean(has != 0));
}

FN(reflect_ownKeys) {
  StateImpl& I = *S.I;
  Object* o = nullptr;
  TRY(target(I, a, o, "ownKeys"));
  Array* r = I.new_array();
  TRY(I.own_keys(o, r->elems, false, true, true));
  return NRes::ret(ov(r));
}

// getPrototypeOf (0), isExtensible (1), preventExtensions (2).
FN(reflect_misc) {
  StateImpl& I = *S.I;
  Object* o = nullptr;
  TRY(target(I, a, o, "getPrototypeOf"));
  if (o->is_proxy) {
    static const char* const helpers[] = {"pxGetProto", "pxIsExt", "pxPrevent"};
    Value r;
    TRY(I.px_call(o, helpers[which(data)], nullptr, 0, r));
    return NRes::ret(r);
  }
  switch (which(data)) {
    case 0: return NRes::ret(o->proto ? ov(o->proto) : Value::null());
    case 1: return NRes::ret(Value::boolean(o->extensible));
    default:
      if (!ta_fixed_length(o)) return NRes::ret(Value::boolean(false));
      o->extensible = false; return NRes::ret(Value::boolean(true));
  }
}

FN(reflect_setPrototypeOf) {
  StateImpl& I = *S.I;
  Object* o = nullptr;
  TRY(target(I, a, o, "setPrototypeOf"));
  if (a[1].t != T_OBJ && !a[1].is_null()) return S.error("TypeError", "Object prototype may only be an Object or null");
  Object* p = a[1].t == T_OBJ ? as_obj(a[1]) : nullptr;
  if (o->is_proxy) {
    Value r, pv = a[1];
    TRY(I.px_call(o, "pxSetProto", &pv, 1, r));
    return NRes::ret(Value::boolean(I.truthy(r)));
  }
  if (p == o->proto) return NRes::ret(Value::boolean(true));
  if (!o->extensible || o == I.object_proto) return NRes::ret(Value::boolean(false));
  for (Object* q = p; q && !q->is_proxy; q = q->proto)
    if (q == o) return NRes::ret(Value::boolean(false));
  o->proto = p;
  return NRes::ret(Value::boolean(true));
}

FN(reflect_getOwnPropertyDescriptor) {
  StateImpl& I = *S.I;
  Object* o = nullptr;
  TRY(target(I, a, o, "getOwnPropertyDescriptor"));
  Value f, r;
  TRY(I.get(ov(I.global), I.intern_ascii("Object"), f));
  TRY(I.get(f, I.intern_ascii("getOwnPropertyDescriptor"), f));
  TRY(I.call(f, Value(), a.argv, a.argc, r));
  return NRes::ret(r);
}

// ---- symbols ----

FN(symbol_for) {
  StateImpl& I = *S.I;
  Str* key;
  TRY(I.to_str(a[0], key));
  for (auto& e : I.sym_registry)
    if (e.first->s == key->s) return NRes::ret(mk(T_SYM, e.second));
  Symbol* y = I.new_symbol(key);
  I.sym_registry.push_back({key, y});
  return NRes::ret(mk(T_SYM, y));
}

FN(symbol_keyFor) {
  StateImpl& I = *S.I;
  if (a[0].t != T_SYM) return S.error("TypeError", I.inspect(a[0], 1) + " is not a symbol");
  for (auto& e : I.sym_registry)
    if (e.second == a[0].p) return NRes::ret(sv(e.first));
  return NRes::ret();
}

FN(species_get) { return NRes::ret(a.this_val); }

FN(function_hasInstance) {
  StateImpl& I = *S.I;
  bool r = false;
  if (I.is_callable(a.this_val)) TRY(I.instance_of(a[0], a.this_val, r, true));
  return NRes::ret(Value::boolean(r));
}

// ---- URI functions ----

static bool hex2(const std::u16string& s, std::size_t i, int& out) {
  if (i + 1 >= s.size()) return false;
  auto h = [](char16_t c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
  int a = h(s[i]), b = h(s[i + 1]);
  if (a < 0 || b < 0) return false;
  out = a * 16 + b;
  return true;
}

// encodeURI (0) and encodeURIComponent (1).
FN(uri_encode) {
  StateImpl& I = *S.I;
  Str* in;
  TRY(I.to_str(a[0], in));
  const std::u16string& s = in->s;
  const char* keep = which(data) ? "-_.!~*'()" : "-_.!~*'();/?:@&=+$,#";
  std::u16string r;
  for (std::size_t i = 0; i < s.size(); i++) {
    std::uint32_t c = s[i];
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || (c < 0x80 && c && strchr(keep, static_cast<int>(c)))) {
      r.push_back(static_cast<char16_t>(c));
      continue;
    }
    if (c >= 0xdc00 && c < 0xe000) return S.error("URIError", "URI malformed");
    if (c >= 0xd800 && c < 0xdc00) {
      if (i + 1 >= s.size() || s[i + 1] < 0xdc00 || s[i + 1] >= 0xe000) return S.error("URIError", "URI malformed");
      c = 0x10000 + ((c - 0xd800) << 10) + (s[++i] - 0xdc00);
    }
    char16_t one[2];
    std::size_t n = 1;
    if (c >= 0x10000) {
      one[0] = static_cast<char16_t>(0xd800 + ((c - 0x10000) >> 10));
      one[1] = static_cast<char16_t>(0xdc00 + ((c - 0x10000) & 0x3ff));
      n = 2;
    } else {
      one[0] = static_cast<char16_t>(c);
    }
    for (unsigned char b : utf16_to_utf8(std::u16string_view(one, n))) {
      char buf[4];
      snprintf(buf, sizeof buf, "%%%02X", b);
      for (char* p = buf; *p; p++) r.push_back(*p);
    }
  }
  return NRes::ret(sv(I.new_str(std::move(r))));
}

// decodeURI (0) and decodeURIComponent (1).
FN(uri_decode) {
  StateImpl& I = *S.I;
  Str* in;
  TRY(I.to_str(a[0], in));
  const std::u16string& s = in->s;
  const char* reserved = which(data) ? "" : ";/?:@&=+$,#";
  std::u16string r;
  for (std::size_t i = 0; i < s.size(); i++) {
    if (s[i] != '%') {
      r.push_back(s[i]);
      continue;
    }
    std::size_t start = i;
    int b;
    if (!hex2(s, i + 1, b)) return S.error("URIError", "URI malformed");
    i += 2;
    if (b < 0x80) {
      if (strchr(reserved, b) && b) r += s.substr(start, 3);
      else r.push_back(static_cast<char16_t>(b));
      continue;
    }
    int n = (b & 0xe0) == 0xc0 ? 2 : (b & 0xf0) == 0xe0 ? 3 : (b & 0xf8) == 0xf0 ? 4 : 0;
    if (!n) return S.error("URIError", "URI malformed");
    std::uint32_t cp = b & (n == 2 ? 0x1f : n == 3 ? 0x0f : 0x07);
    for (int k = 1; k < n; k++) {
      int c;
      if (i + 1 >= s.size() || s[i + 1] != '%' || !hex2(s, i + 2, c) || (c & 0xc0) != 0x80) return S.error("URIError", "URI malformed");
      cp = (cp << 6) | (c & 0x3f);
      i += 3;
    }
    static const std::uint32_t least[] = {0, 0, 0x80, 0x800, 0x10000};
    if (cp < least[n] || cp > 0x10ffff || (cp >= 0xd800 && cp < 0xe000)) return S.error("URIError", "URI malformed");
    if (cp >= 0x10000) {
      r.push_back(static_cast<char16_t>(0xd800 + ((cp - 0x10000) >> 10)));
      r.push_back(static_cast<char16_t>(0xdc00 + ((cp - 0x10000) & 0x3ff)));
    } else {
      r.push_back(static_cast<char16_t>(cp));
    }
  }
  return NRes::ret(sv(I.new_str(std::move(r))));
}

// Annex B: escape (0) and unescape (1).
FN(annexb_escape) {
  StateImpl& I = *S.I;
  Str* in;
  TRY(I.to_str(a[0], in));
  const std::u16string& s = in->s;
  std::u16string r;
  if (which(data) == 0) {
    for (char16_t c : s) {
      if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || (c < 0x80 && c && strchr("@*_+-./", c))) {
        r.push_back(c);
        continue;
      }
      char buf[8];
      snprintf(buf, sizeof buf, c < 256 ? "%%%02X" : "%%u%04X", static_cast<unsigned>(c));
      for (char* p = buf; *p; p++) r.push_back(*p);
    }
  } else {
    for (std::size_t i = 0; i < s.size(); i++) {
      int hi, lo;
      if (s[i] == '%' && i + 5 < s.size() + 0 && s[i + 1] == 'u' && hex2(s, i + 2, hi) && hex2(s, i + 4, lo)) {
        r.push_back(static_cast<char16_t>(hi * 256 + lo));
        i += 5;
      } else if (s[i] == '%' && hex2(s, i + 1, lo)) {
        r.push_back(static_cast<char16_t>(lo));
        i += 2;
      } else {
        r.push_back(s[i]);
      }
    }
  }
  return NRes::ret(sv(I.new_str(std::move(r))));
}

void init_lib_more(StateImpl& I) {
  auto def = [&](Object* o, const char* name, NativeFn fn, int length, void* data = nullptr) {
    I.set_data(o, name, ov(I.new_native(name, fn, length, data)), P_WRITABLE | P_CONFIG);
  };
  auto tag = [&](Object* o, const char* name) { I.add_prop(o, I.sym_toStringTag, sv(I.intern_ascii(name)), P_CONFIG); };
  Value symbol_v = I.get_data(I.global, I.intern_ascii("Symbol"));
  Object* symbol = as_obj(symbol_v);
  struct {
    Symbol** slot;
    const char* name;
  } wk[] = {{&I.sym_asyncIterator, "asyncIterator"}, {&I.sym_hasInstance, "hasInstance"},   {&I.sym_toPrimitive, "toPrimitive"},
            {&I.sym_toStringTag, "toStringTag"},     {&I.sym_species, "species"},           {&I.sym_isConcatSpreadable, "isConcatSpreadable"},
            {&I.sym_unscopables, "unscopables"}};
  for (auto& w : wk) I.set_data(symbol, w.name, mk(T_SYM, *w.slot), 0);
  std::size_t others = 0;
  for (const char* name : {"match", "matchAll", "replace", "search", "split", "dispose", "asyncDispose"}) {
    Symbol* y;
    if (I.realms.empty()) {
      y = I.new_symbol(I.intern_ascii((std::string("Symbol.") + name).c_str()));
      I.perm.push_back(y);
    } else {
      y = I.sym_other[others++];
    }
    if (I.realms.empty()) I.sym_other.push_back(y);
    I.set_data(symbol, name, mk(T_SYM, y), 0);
  }
  def(symbol, "for", symbol_for, 1);
  def(symbol, "keyFor", symbol_keyFor, 1);
  tag(I.symbol_proto, "Symbol");
  tag(I.map_proto, "Map");
  tag(I.set_proto, "Set");
  for (const char* name : {"Math", "JSON"}) tag(as_obj(I.get_data(I.global, I.intern_ascii(name))), name);
  for (const char* name : {"Array", "Map", "Set"}) {
    Accessor* acc = new Accessor;
    I.link(acc, G_ACC);
    acc->get = ov(I.new_native("get [Symbol.species]", species_get, 0));
    I.add_prop(as_obj(I.get_data(I.global, I.intern_ascii(name))), I.sym_species, mk(T_OBJ, acc), P_ACCESSOR | P_CONFIG);
  }
  I.add_prop(I.function_proto, I.sym_hasInstance, ov(I.new_native("[Symbol.hasInstance]", function_hasInstance, 1)), 0);

  Object* reflect = I.new_object();
  I.set_data(I.global, "Reflect", ov(reflect));
  tag(reflect, "Reflect");
  def(reflect, "apply", reflect_apply, 3);
  def(reflect, "construct", reflect_construct, 2);
  def(reflect, "defineProperty", reflect_defineProperty, 3);
  def(reflect, "deleteProperty", reflect_deleteProperty, 2);
  def(reflect, "get", reflect_get, 2);
  def(reflect, "set", reflect_set, 3);
  def(reflect, "has", reflect_has, 2);
  def(reflect, "ownKeys", reflect_ownKeys, 1);
  def(reflect, "getPrototypeOf", reflect_misc, 1, num(0));
  def(reflect, "isExtensible", reflect_misc, 1, num(1));
  def(reflect, "preventExtensions", reflect_misc, 1, num(2));
  def(reflect, "setPrototypeOf", reflect_setPrototypeOf, 2);
  def(reflect, "getOwnPropertyDescriptor", reflect_getOwnPropertyDescriptor, 2);

  def(I.global, "encodeURI", uri_encode, 1, num(0));
  def(I.global, "encodeURIComponent", uri_encode, 1, num(1));
  def(I.global, "decodeURI", uri_decode, 1, num(0));
  def(I.global, "decodeURIComponent", uri_decode, 1, num(1));
  def(I.global, "escape", annexb_escape, 1, num(0));
  def(I.global, "unescape", annexb_escape, 1, num(1));
}

}  // namespace js
}  // namespace nfcast
