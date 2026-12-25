// nfcast-js: ArrayBuffer, the typed arrays and DataView (docs/notes/nfcast-js.md). The element access is here (obj.cpp and
// the evaluator call it for index keys); the %TypedArray%.prototype methods are in the prelude, over length and indices.
#include <algorithm>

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

static const struct {
  const char* name;
  int size;
} kKinds[] = {{"Int8Array", 1},   {"Uint8Array", 1},   {"Uint8ClampedArray", 1}, {"Int16Array", 2},  {"Uint16Array", 2},
              {"Int32Array", 4},  {"Uint32Array", 4},  {"Float32Array", 4},      {"Float64Array", 8}, {"Float16Array", 2},
              {"BigInt64Array", 8}, {"BigUint64Array", 8}};

static double f16_to_double(std::uint16_t h) {
  int sign = h >> 15, exp = (h >> 10) & 31, frac = h & 1023;
  double v = exp == 0 ? std::ldexp(frac, -24) : exp == 31 ? (frac ? NAN : INFINITY) : std::ldexp(frac + 1024, exp - 25);
  return sign ? -v : v;
}

static std::uint16_t double_to_f16(double d) {
  std::uint16_t sign = std::signbit(d) ? 0x8000 : 0;
  if (d != d) return 0x7e00;
  d = std::fabs(d);
  if (d == 0) return sign;
  if (std::isinf(d) || d >= 65520.0) return sign | 0x7c00;
  int e;
  double m = std::frexp(d, &e);  // d = m * 2^e, m in [0.5, 1)
  e += 14;                       // the biased exponent of a normal number, minus one
  if (e <= 0) {                  // subnormal: units of 2^-24
    double q = std::ldexp(d, 24), r = std::nearbyint(q);
    return sign | static_cast<std::uint16_t>(r);
  }
  double q = std::ldexp(m, 11), r = std::nearbyint(q);  // 11 significant bits, ties to even (the default rounding mode)
  int frac = static_cast<int>(r) - 1024;
  if (frac == 1024) frac = 0, e++;
  return sign | static_cast<std::uint16_t>((e << 10) | frac);
}

double f16round(double d) { return f16_to_double(double_to_f16(d)); }

std::size_t buffer_length(Object* b) { return static_cast<ArrayBufferObj*>(b)->bytes.size(); }

// The elements a typed array has now: 0 when its buffer is detached or no longer covers it.
bool ta_out_of_bounds(TypedArrayObj* t) {
  if (t->buf->detached) return true;
  std::size_t n = t->buf->bytes.size();
  if (t->offset > n) return true;
  return t->length >= 0 && t->offset + static_cast<std::size_t>(t->length) * kKinds[t->kind].size > n;
}

std::size_t ta_length(Object* o) {
  TypedArrayObj* t = static_cast<TypedArrayObj*>(o);
  if (ta_out_of_bounds(t)) return 0;
  if (t->length >= 0) return static_cast<std::size_t>(t->length);
  return (t->buf->bytes.size() - t->offset) / kKinds[t->kind].size;
}

bool ta_can_freeze(Object* o) {
  TypedArrayObj* t = static_cast<TypedArrayObj*>(o);
  return t->buf->immutable || (t->length >= 0 && t->buf->max_length < 0 && ta_length(o) == 0);
}

static double load(const std::uint8_t* p, int kind) {
  switch (kind) {
    case K_I8: return static_cast<std::int8_t>(*p);
    case K_U8:
    case K_U8C: return *p;
    case K_I16: {
      std::int16_t v;
      memcpy(&v, p, 2);
      return v;
    }
    case K_U16: {
      std::uint16_t v;
      memcpy(&v, p, 2);
      return v;
    }
    case K_I32: {
      std::int32_t v;
      memcpy(&v, p, 4);
      return v;
    }
    case K_U32: {
      std::uint32_t v;
      memcpy(&v, p, 4);
      return v;
    }
    case K_F32: {
      float v;
      memcpy(&v, p, 4);
      return v;
    }
    case K_F16: {
      std::uint16_t v;
      memcpy(&v, p, 2);
      return f16_to_double(v);
    }
    default: {
      double v;
      memcpy(&v, p, 8);
      return v;
    }
  }
}

static std::uint32_t wrap32(double d) {
  if (d != d || std::isinf(d)) return 0;
  double m = std::fmod(std::trunc(d), 4294967296.0);
  if (m < 0) m += 4294967296.0;
  return static_cast<std::uint32_t>(m);
}

static void store(std::uint8_t* p, int kind, double d) {
  switch (kind) {
    case K_I8:
    case K_U8: *p = static_cast<std::uint8_t>(wrap32(d)); break;
    case K_U8C: *p = d != d || d <= 0 ? 0 : d >= 255 ? 255 : static_cast<std::uint8_t>(std::nearbyint(d)); break;
    case K_I16:
    case K_U16: {
      std::uint16_t v = static_cast<std::uint16_t>(wrap32(d));
      memcpy(p, &v, 2);
      break;
    }
    case K_I32:
    case K_U32: {
      std::uint32_t v = wrap32(d);
      memcpy(p, &v, 4);
      break;
    }
    case K_F32: {
      float v = static_cast<float>(d);
      memcpy(p, &v, 4);
      break;
    }
    case K_F16: {
      std::uint16_t v = double_to_f16(d);
      memcpy(p, &v, 2);
      break;
    }
    default: memcpy(p, &d, 8);
  }
}

// An element of a BigInt64Array or BigUint64Array, read and written as a BigInt.
static Value load_big(StateImpl& I, const std::uint8_t* p, int kind) {
  std::uint64_t bits;
  Value out;
  memcpy(&bits, p, 8);
  I.bigint_from_i64(static_cast<std::int64_t>(bits), kind == K_I64, out);
  return out;
}

bool ta_get_index(StateImpl& I, Object* o, std::uint32_t i, Value& out) {
  TypedArrayObj* t = static_cast<TypedArrayObj*>(o);
  if (i >= ta_length(o)) return false;
  if (t->kind >= K_I64) {
    out = load_big(I, t->buf->bytes.data() + t->offset + static_cast<std::size_t>(i) * 8, t->kind);
    return true;
  }
  out = Value::number(load(t->buf->bytes.data() + t->offset + static_cast<std::size_t>(i) * kKinds[t->kind].size, t->kind));
  return true;
}

bool ta_put_index(StateImpl& I, Object* o, std::uint32_t i, Value v) {
  TypedArrayObj* t = static_cast<TypedArrayObj*>(o);
  if (t->kind >= K_I64) {
    Value big;
    if (!I.to_bigint(v, big)) return false;
    std::uint64_t bits = I.bigint_to_u64(big);
    if (i < ta_length(o) && !t->buf->immutable) memcpy(t->buf->bytes.data() + t->offset + static_cast<std::size_t>(i) * 8, &bits, 8);
    return true;
  }
  double d;
  if (!I.to_number(v, d)) return false;  // the conversion comes first: it may detach or shrink the buffer
  if (i < ta_length(o) && !t->buf->immutable) store(t->buf->bytes.data() + t->offset + static_cast<std::size_t>(i) * kKinds[t->kind].size, t->kind, d);
  return true;
}

static bool to_index(StateImpl& I, Value v, double& out, const char* what) {
  if (v.is_undefined()) {
    out = 0;
    return true;
  }
  if (!I.to_integer(v, out)) return false;
  if (out < 0 || out > 9007199254740991.0) return I.throw_error("RangeError", "Invalid %s", what);
  return true;
}

static ArrayBufferObj* new_buffer(StateImpl& I, Object* proto, double len) {
  if (len > 1073741824.0) {
    I.throw_error("RangeError", "Array buffer allocation failed");
    return nullptr;
  }
  ArrayBufferObj* b = new ArrayBufferObj;
  b->cls = C_ARRAYBUFFER;
  b->proto = proto;
  I.link(b, G_OBJ);
  b->bytes.assign(static_cast<std::size_t>(len), 0);
  return b;
}

static TypedArrayObj* new_typed(StateImpl& I, int kind, Object* proto, ArrayBufferObj* buf, std::size_t offset, std::ptrdiff_t length) {
  TypedArrayObj* t = new TypedArrayObj;
  t->cls = C_TYPEDARRAY;
  t->proto = proto;
  t->kind = static_cast<std::uint8_t>(kind);
  t->buf = buf;
  t->offset = offset;
  t->length = length;
  I.link(t, G_OBJ);
  return t;
}

static bool is_buffer(Value v) { return v.t == T_OBJ && as_obj(v)->cls == C_ARRAYBUFFER; }
static bool is_typed(Value v) { return v.t == T_OBJ && as_obj(v)->cls == C_TYPEDARRAY; }

// ---- ArrayBuffer ----

FN(buffer_ctor) {
  StateImpl& I = *S.I;
  bool shared = data != nullptr;
  if (!a.is_construct()) return S.error("TypeError", shared ? "Constructor SharedArrayBuffer requires 'new'" : "Constructor ArrayBuffer requires 'new'");
  double len, max = -1;
  TRY(to_index(I, a[0], len, "array buffer length"));
  if (a[1].t == T_OBJ) {
    Value m;
    TRY(I.get(a[1], I.intern_ascii("maxByteLength"), m));
    if (!m.is_undefined()) {
      TRY(to_index(I, m, max, "array buffer max length"));
      if (len > max) return S.error("RangeError", "Invalid array buffer max length");
    }
  }
  Object* proto = proto_for(I, a, shared ? I.sharedbuffer_proto : I.arraybuffer_proto);
  TRY(proto);
  if (max > 1099511627776.0) return S.error("RangeError", "Array buffer allocation failed");
  ArrayBufferObj* b = new_buffer(I, proto, len);
  TRY(b);
  b->max_length = max;
  b->shared = shared;
  return NRes::ret(ov(b));
}

// The receiver of an ArrayBuffer.prototype method, or (SHARED) of a SharedArrayBuffer.prototype one.
static ArrayBufferObj* buffer_this(StateImpl& I, const CallArgs& a, const char* what, bool shared = false) {
  if (is_buffer(a.this_val) && static_cast<ArrayBufferObj*>(as_obj(a.this_val))->shared == shared) return static_cast<ArrayBufferObj*>(as_obj(a.this_val));
  I.throw_type("%s.prototype.%s called on incompatible receiver %s", shared ? "SharedArrayBuffer" : "ArrayBuffer", what, I.inspect(a.this_val, 1).c_str());
  return nullptr;
}

// byteLength (0), maxByteLength (1), resizable (2), detached (3).
FN(buffer_get) {
  StateImpl& I = *S.I;
  ArrayBufferObj* b = buffer_this(I, a, "byteLength", which(data) & 8);
  TRY(b);
  switch (which(data) & 7) {
    case 0: return NRes::ret(Value::number(static_cast<double>(b->bytes.size())));
    case 1: return NRes::ret(Value::number(b->detached ? 0 : b->max_length >= 0 ? b->max_length : static_cast<double>(b->bytes.size())));
    case 2: return NRes::ret(Value::boolean(b->max_length >= 0));
    case 3: return NRes::ret(Value::boolean(b->detached));
    default: return NRes::ret(Value::boolean(b->immutable));
  }
}

FN(buffer_slice) {
  StateImpl& I = *S.I;
  bool shared = data != nullptr;
  ArrayBufferObj* b = buffer_this(I, a, "slice", shared);
  TRY(b);
  if (b->detached) return S.error("TypeError", "Cannot perform ArrayBuffer.prototype.slice on a detached ArrayBuffer");
  double len = static_cast<double>(b->bytes.size()), from = 0, to = len;
  if (!a[0].is_undefined()) {
    TRY(I.to_integer(a[0], from));
    from = from < 0 ? std::max(len + from, 0.0) : std::min(from, len);
  }
  if (!a[1].is_undefined()) {
    TRY(I.to_integer(a[1], to));
    to = to < 0 ? std::max(len + to, 0.0) : std::min(to, len);
  }
  double n = std::max(to - from, 0.0);
  // The species constructor makes the result.
  Value ctor, species, made;
  TRY(I.get(a.this_val, I.a_constructor, ctor));
  Value dflt = I.get_data(I.global, I.intern_ascii(shared ? "SharedArrayBuffer" : "ArrayBuffer"));
  if (ctor.is_undefined()) {
    ctor = dflt;
  } else {
    if (ctor.t != T_OBJ) return S.error("TypeError", "The constructor property is not an object");
    TRY(I.get(ctor, I.sym_species, species));
    ctor = species.is_nullish() ? dflt : species;
  }
  Value arg = Value::number(n);
  TRY(I.construct(ctor, &arg, 1, made));
  if (!is_buffer(made) || static_cast<ArrayBufferObj*>(as_obj(made))->shared != shared) return S.error("TypeError", "The species constructor did not return a buffer of the same kind");
  ArrayBufferObj* r = static_cast<ArrayBufferObj*>(as_obj(made));
  if (r->detached) return S.error("TypeError", "The species constructor returned a detached ArrayBuffer");
  if (r == b) return S.error("TypeError", "The species constructor returned the same ArrayBuffer");
  if (r->immutable) return S.error("TypeError", "The species constructor returned an immutable ArrayBuffer");
  if (static_cast<double>(r->bytes.size()) < n) return S.error("TypeError", "The species constructor returned a too small ArrayBuffer");
  if (b->detached) return S.error("TypeError", "The ArrayBuffer was detached");
  std::size_t have = b->bytes.size(), f = static_cast<std::size_t>(from);
  if (f < have && n > 0) memcpy(r->bytes.data(), b->bytes.data() + f, std::min(static_cast<std::size_t>(n), have - f));
  return NRes::ret(made);
}

FN(buffer_resize) {
  StateImpl& I = *S.I;
  bool shared = data != nullptr;  // SharedArrayBuffer.prototype.grow: never shrinks
  ArrayBufferObj* b = buffer_this(I, a, shared ? "grow" : "resize", shared);
  TRY(b);
  if (b->max_length < 0) return S.error("TypeError", "The buffer has a fixed length");
  double len;
  TRY(to_index(I, a[0], len, "array buffer length"));
  if (b->detached) return S.error("TypeError", "Cannot resize a detached ArrayBuffer");
  if (len > b->max_length || (shared && len < static_cast<double>(b->bytes.size()))) return S.error("RangeError", "Invalid length parameter");
  b->bytes.resize(static_cast<std::size_t>(len), 0);
  return NRes::ret();
}

// transfer (0) and transferToFixedLength (1): the bytes move to a new buffer and this one is detached.
FN(buffer_transfer) {
  StateImpl& I = *S.I;
  ArrayBufferObj* b = buffer_this(I, a, "transfer");
  TRY(b);
  double len = static_cast<double>(b->bytes.size());
  if (!a[0].is_undefined()) TRY(to_index(I, a[0], len, "array buffer length"));
  if (b->immutable) return S.error("TypeError", "Cannot transfer an immutable ArrayBuffer");
  if (b->detached) return S.error("TypeError", "Cannot transfer a detached ArrayBuffer");
  ArrayBufferObj* r = new_buffer(I, I.arraybuffer_proto, 0);
  TRY(r);
  r->bytes.swap(b->bytes);
  r->bytes.resize(static_cast<std::size_t>(len), 0);
  if (which(data) == 0 && b->max_length >= 0) r->max_length = b->max_length;
  if (r->max_length >= 0 && len > r->max_length) return S.error("RangeError", "Invalid array buffer length");
  b->detached = true;
  r->immutable = which(data) == 2;
  return NRes::ret(ov(r));
}

FN(buffer_slice_immutable) {
  StateImpl& I = *S.I;
  ArrayBufferObj* b = buffer_this(I, a, "sliceToImmutable");
  TRY(b);
  if (b->detached) return S.error("TypeError", "Cannot slice a detached ArrayBuffer");
  double len = static_cast<double>(b->bytes.size()), from = 0, to = len;
  if (!a[0].is_undefined()) TRY(I.to_integer(a[0], from));
  if (!a[1].is_undefined()) TRY(I.to_integer(a[1], to));
  from = from < 0 ? std::max(len + from, 0.0) : std::min(from, len);
  to = to < 0 ? std::max(len + to, 0.0) : std::min(to, len);
  double n = std::max(to - from, 0.0);
  if (b->detached) return S.error("TypeError", "The ArrayBuffer was detached");
  if (static_cast<double>(b->bytes.size()) < to) return S.error("RangeError", "The ArrayBuffer was shrunk below the end of the slice");
  ArrayBufferObj* r = new_buffer(I, I.arraybuffer_proto, n);
  TRY(r);
  if (n > 0) memcpy(r->bytes.data(), b->bytes.data() + static_cast<std::size_t>(from), static_cast<std::size_t>(n));
  r->immutable = true;
  return NRes::ret(ov(r));
}

FN(buffer_isView) { return NRes::ret(Value::boolean(is_typed(a[0]) || (a[0].t == T_OBJ && as_obj(a[0])->cls == C_DATAVIEW))); }

// ---- typed arrays ----

FN(typed_abstract) { return S.error("TypeError", "Abstract class TypedArray not directly constructable"); }

FN(typed_ctor) {
  StateImpl& I = *S.I;
  int kind = which(data);
  int es = kKinds[kind].size;
  if (!a.is_construct()) return S.error("TypeError", std::string("Constructor ") + kKinds[kind].name + " requires 'new'");
  Value src = a[0];
  double len = 0;
  if (src.t != T_OBJ) TRY(to_index(I, src, len, "typed array length"));
  Object* proto = proto_for(I, a, I.typed_protos[kind]);
  TRY(proto);
  if (src.t != T_OBJ) {
    ArrayBufferObj* b = new_buffer(I, I.arraybuffer_proto, len * es);
    TRY(b);
    return NRes::ret(ov(new_typed(I, kind, proto, b, 0, static_cast<std::ptrdiff_t>(len))));
  }
  if (is_buffer(src)) {
    ArrayBufferObj* b = static_cast<ArrayBufferObj*>(as_obj(src));
    double offset, length = -1;
    TRY(to_index(I, a[1], offset, "offset"));
    if (std::fmod(offset, es) != 0) return S.error("RangeError", std::string("start offset of ") + kKinds[kind].name + " should be a multiple of " + std::to_string(es));
    if (!a[2].is_undefined()) TRY(to_index(I, a[2], length, "typed array length"));
    if (b->detached) return S.error("TypeError", "Cannot construct a typed array on a detached ArrayBuffer");
    double have = static_cast<double>(b->bytes.size());
    if (length < 0) {
      if (b->max_length >= 0) {
        if (offset > have) return S.error("RangeError", "Start offset is outside the bounds of the buffer");
        return NRes::ret(ov(new_typed(I, kind, proto, b, static_cast<std::size_t>(offset), -1)));  // tracks the buffer's length
      }
      if (std::fmod(have, es) != 0) return S.error("RangeError", std::string("byte length of ") + kKinds[kind].name + " should be a multiple of " + std::to_string(es));
      if (offset > have) return S.error("RangeError", "Start offset is outside the bounds of the buffer");
      length = (have - offset) / es;
    } else if (offset + length * es > have) {
      return S.error("RangeError", "Invalid typed array length: " + std::to_string(static_cast<long long>(length)));
    }
    return NRes::ret(ov(new_typed(I, kind, proto, b, static_cast<std::size_t>(offset), static_cast<std::ptrdiff_t>(length))));
  }
  Values values;
  if (is_typed(src)) {
    TypedArrayObj* t = static_cast<TypedArrayObj*>(as_obj(src));
    if (ta_out_of_bounds(t)) return S.error("TypeError", "Cannot construct a typed array from a detached or out-of-bounds one");
    std::size_t n = ta_length(t);
    for (std::size_t i = 0; i < n; i++) {
      Value v;
      ta_get_index(I, t, static_cast<std::uint32_t>(i), v);
      values.push_back(v);
    }
  } else {
    Value m;
    TRY(I.get(src, I.sym_iterator, m));
    if (!m.is_nullish()) {
      if (!I.is_callable(m)) return S.error("TypeError", "Symbol.iterator is not a function");
      TRY(I.iterate(src, values));
    } else {
      Value lv;
      double len;
      TRY(I.get(src, I.a_length, lv));
      TRY(I.to_integer(lv, len));
      if (len > 1073741824.0) return S.error("RangeError", "Invalid typed array length");
      for (double i = 0; i < len; i++) {
        Value e;
        TRY(I.get_prop(src, I.key_index(static_cast<std::uint32_t>(i)), e) >= 0);
        values.push_back(e);
      }
    }
  }
  ArrayBufferObj* b = new_buffer(I, I.arraybuffer_proto, static_cast<double>(values.size()) * es);
  TRY(b);
  TypedArrayObj* t = new_typed(I, kind, proto, b, 0, static_cast<std::ptrdiff_t>(values.size()));
  int pin = S.pin(ov(t));
  bool ok = true;
  for (std::size_t i = 0; ok && i < values.size(); i++) ok = ta_put_index(I, t, static_cast<std::uint32_t>(i), values[i]);
  S.unpin(pin);
  TRY(ok);
  return NRes::ret(ov(t));
}

// buffer (0), byteLength (1), byteOffset (2), length (3), Symbol.toStringTag (4).
FN(typed_get) {
  StateImpl& I = *S.I;
  int what = which(data);
  if (!is_typed(a.this_val)) {
    if (what == 4) return NRes::ret();
    I.throw_type("TypedArray getter called on incompatible receiver %s", I.inspect(a.this_val, 1).c_str());
    return NRes::err();
  }
  TypedArrayObj* t = static_cast<TypedArrayObj*>(as_obj(a.this_val));
  bool gone = ta_out_of_bounds(t);
  switch (what) {
    case 0: return NRes::ret(ov(t->buf));
    case 1: return NRes::ret(Value::number(gone ? 0 : static_cast<double>(ta_length(t) * kKinds[t->kind].size)));
    case 2: return NRes::ret(Value::number(gone ? 0 : static_cast<double>(t->offset)));
    case 3: return NRes::ret(Value::number(static_cast<double>(ta_length(t))));
    default: return NRes::ret(sv(I.intern_ascii(kKinds[t->kind].name)));
  }
}

bool is_ta_length(Value getter) {
  if (getter.t != T_OBJ || as_obj(getter)->cls != C_FUNCTION) return false;
  const Function* f = static_cast<const Function*>(as_obj(getter));
  return f->fkind == F_NATIVE && f->native == typed_get && which(f->data) == 3;
}

// The prelude's taLength(x): the length of a typed array that is still in bounds, a TypeError otherwise.
FN(typed_validate) {
  StateImpl& I = *S.I;
  if (!is_typed(a[0])) {
    I.throw_type("%s is not a typed array", I.inspect(a[0], 1).c_str());
    return NRes::err();
  }
  TypedArrayObj* t = static_cast<TypedArrayObj*>(as_obj(a[0]));
  if (ta_out_of_bounds(t)) return S.error("TypeError", "Cannot perform the operation on a detached or out-of-bounds typed array");
  return NRes::ret(Value::number(static_cast<double>(ta_length(t))));
}

// The prelude's taInfo(x): [is a typed array, its default constructor, whether it tracks its buffer's length].
// taCopy(to, from, start, end): slice()'s copy of the elements, byte for byte; false when their kinds differ.
FN(typed_copy) {
  TypedArrayObj *to = static_cast<TypedArrayObj*>(as_obj(a[0])), *from = static_cast<TypedArrayObj*>(as_obj(a[1]));
  if (to->kind != from->kind) return NRes::ret(Value::boolean(false));
  std::size_t size = kKinds[to->kind].size, start = static_cast<std::size_t>(a[2].n), end = std::min(static_cast<std::size_t>(a[3].n), ta_length(from));
  if (end <= start) return NRes::ret(Value::boolean(true));
  std::size_t n = std::min(end - start, ta_length(to)) * size;
  auto* d = to->buf->bytes.data() + to->offset;
  auto* s = from->buf->bytes.data() + from->offset + start * size;
  if (to->buf != from->buf) memcpy(d, s, n);
  else
    for (std::size_t i = 0; i < n; i++) d[i] = s[i];  // from the first on, which shows when they overlap
  return NRes::ret(Value::boolean(true));
}

FN(typed_info) {
  StateImpl& I = *S.I;
  Array* r = I.new_array(7);
  r->elems[0] = Value::boolean(is_typed(a[0]));
  if (is_typed(a[0])) {
    TypedArrayObj* t = static_cast<TypedArrayObj*>(as_obj(a[0]));
    r->elems[1] = ov(I.typed_ctors[t->kind]);
    r->elems[2] = Value::boolean(t->length < 0);
    r->elems[3] = Value::boolean(t->kind >= K_I64);
    r->elems[4] = Value::boolean(t->buf->immutable);
    r->elems[6] = Value::number(t->kind);
    r->elems[5] = Value::number(static_cast<double>(t->offset));
  }
  return NRes::ret(ov(r));
}

FN(typed_iter) {
  StateImpl& I = *S.I;
  if (!is_typed(a.this_val)) {
    I.throw_type("%s is not a typed array", I.inspect(a.this_val, 1).c_str());
    return NRes::err();
  }
  if (ta_out_of_bounds(static_cast<TypedArrayObj*>(as_obj(a.this_val)))) return S.error("TypeError", "Cannot iterate a detached or out-of-bounds typed array");
  return NRes::ret(ov(I.new_iter(IT_TYPED, static_cast<IterWhat>(which(data)), a.this_val)));
}

// ---- DataView ----

FN(dataview_ctor) {
  StateImpl& I = *S.I;
  if (!a.is_construct()) return S.error("TypeError", "Constructor DataView requires 'new'");
  if (!is_buffer(a[0])) return S.error("TypeError", "First argument to DataView constructor must be an ArrayBuffer");
  ArrayBufferObj* b = static_cast<ArrayBufferObj*>(as_obj(a[0]));
  double offset, length = -1;
  TRY(to_index(I, a[1], offset, "DataView offset"));
  if (b->detached) return S.error("TypeError", "Cannot construct a DataView on a detached ArrayBuffer");
  if (offset > static_cast<double>(b->bytes.size())) return S.error("RangeError", "Start offset is outside the bounds of the buffer");
  if (!a[2].is_undefined()) {
    double had = static_cast<double>(b->bytes.size());  // before the conversion, which may detach it
    TRY(to_index(I, a[2], length, "DataView length"));
    if (offset + length > had) return S.error("RangeError", "Invalid DataView length");
  }
  Object* proto = proto_for(I, a, I.dataview_proto);
  TRY(proto);
  if (b->detached) return S.error("TypeError", "Cannot construct a DataView on a detached ArrayBuffer");
  if (offset > static_cast<double>(b->bytes.size()) || (length >= 0 && offset + length > static_cast<double>(b->bytes.size()))) return S.error("RangeError", "Invalid DataView length");
  DataViewObj* v = new DataViewObj;
  v->cls = C_DATAVIEW;
  v->proto = proto;
  v->buf = b;
  v->offset = static_cast<std::size_t>(offset);
  v->length = length < 0 && b->max_length < 0 ? static_cast<std::ptrdiff_t>(b->bytes.size() - v->offset) : static_cast<std::ptrdiff_t>(length);
  I.link(v, G_OBJ);
  return NRes::ret(ov(v));
}

// A view's byte length now: false (a TypeError) when its buffer is detached or no longer covers it.
static bool view_length(StateImpl& I, DataViewObj* v, std::size_t& out) {
  std::size_t have = v->buf->bytes.size();
  if (v->buf->detached || v->offset > have || (v->length >= 0 && v->offset + static_cast<std::size_t>(v->length) > have)) return I.throw_type("The DataView is detached or out of bounds");
  out = v->length >= 0 ? static_cast<std::size_t>(v->length) : have - v->offset;
  return true;
}

static DataViewObj* view_this(StateImpl& I, const CallArgs& a) {
  if (a.this_val.t == T_OBJ && as_obj(a.this_val)->cls == C_DATAVIEW) return static_cast<DataViewObj*>(as_obj(a.this_val));
  I.throw_type("DataView method called on incompatible receiver %s", I.inspect(a.this_val, 1).c_str());
  return nullptr;
}

// buffer (0), byteLength (1), byteOffset (2).
FN(dataview_get) {
  StateImpl& I = *S.I;
  DataViewObj* v = view_this(I, a);
  TRY(v);
  if (which(data) == 0) return NRes::ret(ov(v->buf));
  std::size_t len, have = v->buf->bytes.size();
  if (v->buf->detached || v->offset > have || (v->length >= 0 && v->offset + static_cast<std::size_t>(v->length) > have)) return NRes::ret(Value::number(0));
  TRY(view_length(I, v, len));
  return NRes::ret(Value::number(static_cast<double>(which(data) == 1 ? len : v->offset)));
}

// getX / setX: data is the element kind, plus 16 for a setter.
FN(dataview_access) {
  StateImpl& I = *S.I;
  DataViewObj* v = view_this(I, a);
  TRY(v);
  int kind = which(data) & 15, es = kKinds[kind].size;
  bool set = which(data) & 16;
  if (set && v->buf->immutable) return S.error("TypeError", "The buffer of the DataView is immutable");
  double at, value = 0;
  TRY(to_index(I, a[0], at, "offset"));
  Value big;
  if (set && kind >= K_I64) TRY(I.to_bigint(a[1], big));
  else if (set) TRY(I.to_number(a[1], value));
  bool little = I.truthy(a[set ? 2 : 1]);
  std::size_t len;
  TRY(view_length(I, v, len));
  if (at + es > static_cast<double>(len)) return S.error("RangeError", "Offset is outside the bounds of the DataView");
  std::uint8_t* p = v->buf->bytes.data() + v->offset + static_cast<std::size_t>(at);
  std::uint8_t tmp[8];
  const std::uint16_t probe = 1;
  bool host_little = *reinterpret_cast<const std::uint8_t*>(&probe) == 1;
  if (set) {
    if (kind >= K_I64) {
      std::uint64_t bits = I.bigint_to_u64(big);
      memcpy(tmp, &bits, 8);
    } else {
      store(tmp, kind, value);
    }
    if (little != host_little) std::reverse(tmp, tmp + es);
    memcpy(p, tmp, es);
    return NRes::ret();
  }
  memcpy(tmp, p, es);
  if (little != host_little) std::reverse(tmp, tmp + es);
  if (kind >= K_I64) return NRes::ret(load_big(I, tmp, kind));
  return NRes::ret(Value::number(load(tmp, kind)));
}

FN(math_f16round) {
  double d;
  TRY(S.I->to_number(a[0], d));
  return NRes::ret(Value::number(f16round(d)));
}

void init_lib_typed(StateImpl& I) {
  auto def = [&](Object* o, const char* name, NativeFn fn, int length, void* data = nullptr) {
    I.set_data(o, name, ov(I.new_native(name, fn, length, data)), P_WRITABLE | P_CONFIG);
  };
  auto getter = [&](Object* o, GcObj* key, const char* name, NativeFn fn, void* data) {
    Accessor* acc = new Accessor;
    I.link(acc, G_ACC);
    acc->get = ov(I.new_native((std::string("get ") + name).c_str(), fn, 0, data));
    I.add_prop(o, key, mk(T_OBJ, acc), P_ACCESSOR | P_CONFIG);
  };
  auto species = [&](Object* ctor) {
    getter(ctor, I.sym_species, "[Symbol.species]", [](State&, const CallArgs& a, void*) { return NRes::ret(a.this_val); }, nullptr);
  };
  I.arraybuffer_proto = I.new_object();
  Function* buffer = def_ctor(I, "ArrayBuffer", buffer_ctor, 1, I.arraybuffer_proto);
  def(buffer, "isView", buffer_isView, 1);
  species(buffer);
  const char* bget[] = {"byteLength", "maxByteLength", "resizable", "detached", "immutable"};
  for (int i = 0; i < 5; i++) getter(I.arraybuffer_proto, I.intern_ascii(bget[i]), bget[i], buffer_get, num(i));
  def(I.arraybuffer_proto, "slice", buffer_slice, 2);
  def(I.arraybuffer_proto, "resize", buffer_resize, 1);
  def(I.arraybuffer_proto, "transfer", buffer_transfer, 0, num(0));
  def(I.arraybuffer_proto, "transferToImmutable", buffer_transfer, 0, num(2));
  def(I.arraybuffer_proto, "sliceToImmutable", buffer_slice_immutable, 2);
  def(I.arraybuffer_proto, "transferToFixedLength", buffer_transfer, 0, num(1));
  I.add_prop(I.arraybuffer_proto, I.sym_toStringTag, sv(I.intern_ascii("ArrayBuffer")), P_CONFIG);

  // SharedArrayBuffer: there is one agent, so it is an ArrayBuffer that grows instead of resizing and cannot be detached.
  I.sharedbuffer_proto = I.new_object();
  Function* sab = I.new_native("SharedArrayBuffer", buffer_ctor, 1, num(1));
  sab->ctor = true;
  I.set_data(sab, I.a_prototype, ov(I.sharedbuffer_proto), 0);
  I.set_data(I.sharedbuffer_proto, I.a_constructor, ov(sab), P_WRITABLE | P_CONFIG);
  I.set_data(I.global, "SharedArrayBuffer", ov(sab));
  species(sab);
  getter(I.sharedbuffer_proto, I.intern_ascii("byteLength"), "byteLength", buffer_get, num(8));
  getter(I.sharedbuffer_proto, I.intern_ascii("maxByteLength"), "maxByteLength", buffer_get, num(9));
  getter(I.sharedbuffer_proto, I.intern_ascii("growable"), "growable", buffer_get, num(10));
  def(I.sharedbuffer_proto, "slice", buffer_slice, 2, num(1));
  def(I.sharedbuffer_proto, "grow", buffer_resize, 1, num(1));
  I.add_prop(I.sharedbuffer_proto, I.sym_toStringTag, sv(I.intern_ascii("SharedArrayBuffer")), P_CONFIG);

  // %TypedArray%: not a global; each concrete constructor inherits from it, each prototype from its prototype.
  I.typed_proto = I.new_object();
  Function* abstract = I.new_native("TypedArray", typed_abstract, 0);
  abstract->ctor = true;
  I.set_data(abstract, I.a_prototype, ov(I.typed_proto), 0);
  I.set_data(I.typed_proto, I.a_constructor, ov(abstract), P_WRITABLE | P_CONFIG);
  species(abstract);
  const char* tget[] = {"buffer", "byteLength", "byteOffset", "length"};
  for (int i = 0; i < 4; i++) getter(I.typed_proto, I.intern_ascii(tget[i]), tget[i], typed_get, num(i));
  getter(I.typed_proto, I.sym_toStringTag, "[Symbol.toStringTag]", typed_get, num(4));
  def(I.typed_proto, "keys", typed_iter, 0, num(IW_KEYS));
  def(I.typed_proto, "entries", typed_iter, 0, num(IW_ENTRIES));
  Value values = ov(I.new_native("values", typed_iter, 0, num(IW_VALUES)));
  I.set_data(I.typed_proto, "values", values);
  I.add_prop(I.typed_proto, I.sym_iterator, values, P_WRITABLE | P_CONFIG);
  I.set_data(I.generics, "TypedArray", ov(abstract));
  I.set_data(I.generics, "taLength", ov(I.new_native("taLength", typed_validate, 1)));
  I.set_data(I.generics, "taCopy", ov(I.new_native("taCopy", typed_copy, 4)));
  I.set_data(I.generics, "taInfo", ov(I.new_native("taInfo", typed_info, 1)));
  for (int k = 0; k < K_COUNT; k++) {
    Object* proto = I.new_object(I.typed_proto);
    I.typed_protos.push_back(proto);
    Function* f = I.new_native(kKinds[k].name, typed_ctor, 3, num(k));
    f->ctor = true;
    I.set_proto_of(f, abstract);
    I.typed_ctors.push_back(f);
    I.set_data(f, I.a_prototype, ov(proto), 0);
    I.set_data(proto, I.a_constructor, ov(f), P_WRITABLE | P_CONFIG);
    I.set_data(f, "BYTES_PER_ELEMENT", Value::number(kKinds[k].size), 0);
    I.set_data(proto, "BYTES_PER_ELEMENT", Value::number(kKinds[k].size), 0);
    I.set_data(I.global, kKinds[k].name, ov(f));
  }

  I.dataview_proto = I.new_object();
  def_ctor(I, "DataView", dataview_ctor, 1, I.dataview_proto);
  const char* vget[] = {"buffer", "byteLength", "byteOffset"};
  for (int i = 0; i < 3; i++) getter(I.dataview_proto, I.intern_ascii(vget[i]), vget[i], dataview_get, num(i));
  I.add_prop(I.dataview_proto, I.sym_toStringTag, sv(I.intern_ascii("DataView")), P_CONFIG);
  struct {
    const char* name;
    int kind;
  } access[] = {{"Int8", K_I8}, {"Uint8", K_U8}, {"Int16", K_I16}, {"Uint16", K_U16}, {"Int32", K_I32}, {"Uint32", K_U32}, {"Float32", K_F32}, {"Float64", K_F64}, {"Float16", K_F16},
                {"BigInt64", K_I64}, {"BigUint64", K_U64}};
  for (auto& x : access) {
    def(I.dataview_proto, (std::string("get") + x.name).c_str(), dataview_access, 1, num(x.kind));
    def(I.dataview_proto, (std::string("set") + x.name).c_str(), dataview_access, 2, num(x.kind | 16));
  }
  def(as_obj(I.get_data(I.global, I.intern_ascii("Math"))), "f16round", math_f16round, 1);
}

// ---- the host's view of buffers ----

Value State::array_buffer(const void* bytes, std::size_t size) {
  ArrayBufferObj* b = new_buffer(*I, I->arraybuffer_proto, static_cast<double>(size));
  if (!b) {
    I->has_exc = false;
    return Value();
  }
  if (bytes && size) memcpy(b->bytes.data(), bytes, size);
  return ov(b);
}

bool State::detach_buffer(Value v) {
  if (!is_buffer(v) || static_cast<ArrayBufferObj*>(as_obj(v))->shared) return false;
  ArrayBufferObj* b = static_cast<ArrayBufferObj*>(as_obj(v));
  std::vector<std::uint8_t>().swap(b->bytes);
  b->detached = true;
  return true;
}

std::uint8_t* State::buffer_bytes(Value v, std::size_t* size, int* bytes_per_element) {
  if (bytes_per_element) *bytes_per_element = 1;
  if (is_buffer(v)) {
    ArrayBufferObj* b = static_cast<ArrayBufferObj*>(as_obj(v));
    *size = b->bytes.size();
    return b->bytes.data();
  }
  if (is_typed(v)) {
    TypedArrayObj* t = static_cast<TypedArrayObj*>(as_obj(v));
    if (bytes_per_element) *bytes_per_element = kKinds[t->kind].size;
    *size = ta_length(t) * kKinds[t->kind].size;
    return ta_out_of_bounds(t) ? nullptr : t->buf->bytes.data() + t->offset;
  }
  if (v.t == T_OBJ && as_obj(v)->cls == C_DATAVIEW) {
    DataViewObj* d = static_cast<DataViewObj*>(as_obj(v));
    std::size_t have = d->buf->bytes.size();
    if (d->buf->detached || d->offset > have) return nullptr;
    *size = d->length >= 0 ? std::min(static_cast<std::size_t>(d->length), have - d->offset) : have - d->offset;
    return d->buf->bytes.data() + d->offset;
  }
  *size = 0;
  return nullptr;
}

}  // namespace js
}  // namespace nfcast
