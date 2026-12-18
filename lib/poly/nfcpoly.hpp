// nfcpoly: evaluate scripts of other languages from C++ and share objects with them, GraalVM-polyglot style.
// Languages: Ruby (nfcast-rb), Lua, Python, JavaScript and Go (yaegi). Each is a backend (nfcpoly_rb.cpp, nfcpoly_lua.cpp, nfcpoly_python.cpp,
// nfcpoly_js.cpp, nfcpoly_go.cpp) that registers itself when linked in; this header and nfcpoly.cpp are the language-neutral core and include
// no interpreter header.
//
//   nfcpoly::Context ctx;
//   ctx.def_class<Vec3>("Vec3").ctor<double, double, double>().field("x", &Vec3::x).method("len2", &Vec3::len2);
//   Vec3 pos{1, 2, 3};
//   ctx.bind("pos", pos);                             // `pos` in a script is this very object, not a copy
//   ctx.bind_fn("scale", &scale);                     // `scale(2.0)` calls the C++ function
//   int r = ctx.eval<int>("ruby", "pos.x * scale(2.0)");
//   double d = ctx.eval<double>("lua", "pos.x * scale(2.0)");        // the same bindings, in Lua
//   double e = ctx.eval<double>("python", "pos.x * scale(2.0)");     // and in Python
//   double f = ctx.eval<double>("js", "pos.x * scale(2.0)");         // and in JavaScript
//   double g = ctx.eval<double>("go", "pos.X() * scale(2.0)");       // and in Go, which is statically typed: typed methods
//
// A C++ exception thrown by a bound function is a script error to the script; an uncaught script error reaches the host
// as nfcpoly::ScriptError, or, when it carries a host exception that nothing rescued, as that very C++ exception.
// See docs/notes/poly.md. There is no sandbox and no time limit: a script runs in the host process with the host's
// privileges. A Context is not thread safe.
#pragma once
#include <cstddef>
#include <cstdint>
#include <exception>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace nfcpoly {

// ---- errors -------------------------------------------------------------------------------------------------
// Base of every error the library reports itself (a bound function's own exceptions are not derived from it).
struct Error : std::runtime_error {
  using std::runtime_error::runtime_error;
};
// eval was asked for a language that is not linked in.
struct UnsupportedLanguage : Error {
  using Error::Error;
};
// The script did not parse. what(): "SyntaxError: message" (the script language's own wording of the message).
struct SyntaxError : Error {
  using Error::Error;
};
// A value could not be converted to the requested C++ type (wrong script type, out of range, class not registered).
struct ConversionError : Error {
  using Error::Error;
};
// A script error nothing rescued. what(): "ClassName: message".
class ScriptError : public Error {
 public:
  ScriptError(std::string cls, std::string msg, std::vector<std::string> backtrace, const void* owner,
              unsigned long serial)
      : Error(cls + ": " + msg), cls_(std::move(cls)), msg_(std::move(msg)), bt_(std::move(backtrace)),
        owner_(owner), serial_(serial) {}
  const std::string& class_name() const { return cls_; }   // "ArgumentError" (Ruby), "ValueError" (Python), "LuaError"
  const std::string& message() const { return msg_; }
  const std::vector<std::string>& backtrace() const { return bt_; }
  // Identify the script error object this was made from, so that a bound function that lets it escape re-raises that
  // very object into the script (each backend keeps the last one).
  const void* owner() const { return owner_; }
  unsigned long serial() const { return serial_; }

 private:
  std::string cls_, msg_;
  std::vector<std::string> bt_;
  const void* owner_;
  unsigned long serial_;
};

class Context;
class Value;
template <class T>
class ClassBuilder;

namespace detail {

struct Impl;   // the context's guts, nfcpoly.cpp
struct Lang;   // one language backend, nfcpoly_lang.hpp
struct Callable;

template <class... T>
struct Tag {};

// A unique address per type, without RTTI.
template <class T>
struct TypeTag {
  static const char tag;
};
template <class T>
const char TypeTag<T>::tag = 0;
template <class T>
const void* type_key() {
  return &TypeTag<std::remove_cv_t<T>>::tag;
}

// A C++ object the scripts co-own: the object goes away when the last script wrapper and the last Var/Value are gone.
struct Owned {
  void* p;
  void (*del)(void*);
  long refs;
};
inline void owned_ref(Owned* o) { ++o->refs; }
inline void owned_unref(Owned* o) {
  if (--o->refs == 0) {
    o->del(o->p);
    delete o;
  }
}
template <class T>
void delete_object(void* p) {
  delete static_cast<T*>(p);
}

// A reference to a script value that the interpreter must not collect. The backend subclasses it. A handle outlives
// its Context safely: when the context goes away it is orphaned (lang becomes null) and only its memory remains.
struct Handle {
  long refs = 1;
  Lang* lang;
  Impl* impl;
  Handle* prev = nullptr;
  Handle* next = nullptr;
  Handle(Lang* l, Impl* i);  // links into the context's list
  virtual ~Handle();         // unlinks
  virtual void orphan() = 0;  // the interpreter is closing: forget the script value without touching the interpreter
};
inline void handle_ref(Handle* h) { ++h->refs; }
inline void handle_unref(Handle* h) {
  if (--h->refs == 0) delete h;
}

struct ClassInfo {  // a registered C++ class; nfcpoly.cpp
  std::string name;
  const void* key = nullptr;
  Callable* ctor = nullptr;
  std::vector<std::pair<std::string, Callable*>> methods;  // receiver-first callables
  struct Prop {
    std::string name;
    Callable* get = nullptr;
    Callable* set = nullptr;
  };
  std::vector<Prop> props;
  // A module: one object whose methods are functions, so Lua and ast call them with a dot (json.decode(s)), not a colon.
  bool module = false;
};

// A language-neutral script value. Script values that are not one of the plain kinds (arrays and maps are converted on
// demand, see Lang::to_var) stay in the interpreter and are held by a Handle. A Map has string keys, in order (keys()[k] is
// the key of a()[k]): a Ruby Hash, a Lua table, a Python dict, a JavaScript plain object.
class Var {
 public:
  enum Kind : unsigned char { Nil, Bool, Int, Float, Str, Arr, Obj, Script, Map };
  Var() : k_(Nil), b_(false), i_(0), d_(0), ci_(nullptr), p_(nullptr), own_(nullptr), h_(nullptr), src_(nullptr) {}
  Var(const Var& o)
      : k_(o.k_), b_(o.b_), i_(o.i_), d_(o.d_), s_(o.s_), a_(o.a_), keys_(o.keys_), ci_(o.ci_), p_(o.p_), own_(o.own_),
        h_(o.h_), src_(o.src_) {
    if (own_) owned_ref(own_);
    if (h_) handle_ref(h_);
  }
  Var(Var&& o) noexcept
      : k_(o.k_), b_(o.b_), i_(o.i_), d_(o.d_), s_(std::move(o.s_)), a_(std::move(o.a_)), keys_(std::move(o.keys_)),
        ci_(o.ci_), p_(o.p_), own_(o.own_), h_(o.h_), src_(o.src_) {
    o.k_ = Nil;
    o.own_ = nullptr;
    o.h_ = nullptr;
  }
  Var& operator=(Var o) noexcept {
    swap(o);
    return *this;
  }
  ~Var() {
    if (own_) owned_unref(own_);
    if (h_) handle_unref(h_);
  }
  void swap(Var& o) noexcept {
    std::swap(k_, o.k_);
    std::swap(b_, o.b_);
    std::swap(i_, o.i_);
    std::swap(d_, o.d_);
    s_.swap(o.s_);
    a_.swap(o.a_);
    keys_.swap(o.keys_);
    std::swap(ci_, o.ci_);
    std::swap(p_, o.p_);
    std::swap(own_, o.own_);
    std::swap(h_, o.h_);
    std::swap(src_, o.src_);
  }

  static Var boolean(bool b) { Var v; v.k_ = Bool; v.b_ = b; return v; }
  static Var integer(long long i) { Var v; v.k_ = Int; v.i_ = i; return v; }
  static Var real(double d) { Var v; v.k_ = Float; v.d_ = d; return v; }
  static Var string(std::string s) { Var v; v.k_ = Str; v.s_ = std::move(s); return v; }
  static Var array(std::vector<Var> a) { Var v; v.k_ = Arr; v.a_ = std::move(a); return v; }
  // keys.size() == vals.size(); a key that appears twice keeps its last value when a script gets the map.
  static Var map(std::vector<std::string> keys, std::vector<Var> vals) {
    Var v;
    v.k_ = Map;
    v.keys_ = std::move(keys);
    v.a_ = std::move(vals);
    return v;
  }
  // A registered C++ object. own may be null (the host owns it); a non-null own gets a reference.
  static Var object(ClassInfo* ci, void* p, Owned* own) {
    Var v;
    v.k_ = Obj;
    v.ci_ = ci;
    v.p_ = p;
    v.own_ = own;
    if (own) owned_ref(own);
    return v;
  }
  // A script value kept in the interpreter; adopts the caller's reference to h.
  static Var script(Handle* h) { Var v; v.k_ = Script; v.h_ = h; v.src_ = h->lang; return v; }

  Kind kind() const { return k_; }
  bool b() const { return b_; }
  long long i() const { return i_; }
  double d() const { return d_; }
  const std::string& s() const { return s_; }
  const std::vector<Var>& a() const { return a_; }             // Arr: the elements; Map: the values
  const std::vector<std::string>& keys() const { return keys_; }  // Map: the keys
  ClassInfo* ci() const { return ci_; }
  void* ptr() const { return p_; }
  Owned* owned() const { return own_; }
  Handle* handle() const { return h_; }
  Lang* src() const { return src_; }          // the language this value came from, null if it was made in C++
  void set_src(Lang* l) { src_ = l; }
  const char* kind_name() const;              // "nil", "boolean", "integer", ... (nfcpoly.cpp)

 private:
  Kind k_;
  bool b_;
  long long i_;
  double d_;
  std::string s_;
  std::vector<Var> a_;
  std::vector<std::string> keys_;
  ClassInfo* ci_;
  void* p_;
  Owned* own_;
  Handle* h_;
  Lang* src_;
};

// The C++ type of a parameter or result of a bound callable, as far as a statically typed script language needs it to write
// the types of the script-side function down (the Go backend). Computed from the template parameters where the callable is
// made; the other backends do not look at it.
struct TypeDesc {
  enum Kind : unsigned char { Void, Bool, Int, UInt, Float, Str, Any, Class, Vec, Opt };
  Kind kind = Void;
  const void* key = nullptr;  // Class: the type_key<T>() of the registered class
  std::vector<TypeDesc> elem;  // Vec and Opt: the element type (one entry)
};
struct Sig {
  std::vector<TypeDesc> params;  // for a method, the receiver comes first
  TypeDesc result;
};

// One bound function or method. invoke gets the receiver (null for a plain function) and exactly arity() arguments;
// the backend's trampoline has checked the count, and turns every C++ exception that leaves invoke into a script error.
struct Callable {
  Impl* impl = nullptr;
  virtual ~Callable() {}
  virtual int arity() const = 0;
  // The fewest arguments a script may pass: the missing trailing ones arrive as nil (a script's None / null / nil), so the
  // parameters from min_arity() on should be std::optional<T> or Value. Equal to arity() unless a binding asks for optional
  // arguments (method_fn / bind_fn with min_args).
  virtual int min_arity() const { return arity(); }
  virtual bool wants_self() const { return false; }  // true for methods: invoke gets the receiver
  virtual Var invoke(const Var* self, const Var* args) = 0;
  virtual bool signature(Sig&) const { return false; }  // fills the parameter and result types; false when not known
};

// ---- implemented in nfcpoly.cpp -------------------------------------------------------------------------------
ClassInfo* find_class(Impl* impl, const void* key);
std::string class_name_hint(const void* key);  // the script name a type was registered under, for messages
[[noreturn]] void conversion_error(const Var& v, const char* want);
[[noreturn]] void range_error(const char* what);
[[noreturn]] void unregistered_class(const void* key);
[[noreturn]] void empty_value();
Var deep(const Var& v);                         // a Script handle converted to plain kinds where it can be; else v
void declare_fn(Impl* impl, const std::string& name, std::unique_ptr<Callable> c);
void declare_value(Impl* impl, const std::string& name, const Var& v);
void declare_variable(Impl* impl, const std::string& name, std::unique_ptr<Callable> get, std::unique_ptr<Callable> set);
ClassInfo* declare_class(Impl* impl, const void* key, const std::string& name);
void declare_method(Impl* impl, ClassInfo* ci, const std::string& name, std::unique_ptr<Callable> c);
void declare_prop(Impl* impl, ClassInfo* ci, const std::string& name, std::unique_ptr<Callable> get,
                  std::unique_ptr<Callable> set);
void declare_ctor(Impl* impl, ClassInfo* ci, std::unique_ptr<Callable> c);
Var eval_in(Impl* impl, std::string_view language, std::string_view code);
Var call_in(const Var& target, const std::string& method, const std::vector<Var>& args);
std::string inspect_of(const Var& v);
std::string type_name_of(const Var& v);
bool is_array_value(const Var& v);
bool is_map_value(const Var& v);
bool bytes_value(const Var& v, std::string& out);  // a string, or a script's bytes object (Lang::bytes)
Impl* impl_for(const Var& v);  // the context a script value came from; throws if it has none or it is gone

// ---- which C++ types are "values" (converted by copy) and which are registered classes (shared by reference) -----
template <class T>
struct is_vector : std::false_type {};
template <class T, class A>
struct is_vector<std::vector<T, A>> : std::true_type {};
template <class T>
struct is_strmap : std::false_type {};  // std::map / std::unordered_map with std::string keys: a script map
template <class T, class C, class A>
struct is_strmap<std::map<std::string, T, C, A>> : std::true_type {};
template <class T, class H, class E, class A>
struct is_strmap<std::unordered_map<std::string, T, H, E, A>> : std::true_type {};
template <class T>
struct is_optional : std::false_type {};
template <class T>
struct is_optional<std::optional<T>> : std::true_type {};
template <class D>
inline constexpr bool is_cstr_v = std::is_same_v<D, const char*> || std::is_same_v<D, char*>;
template <class D>
inline constexpr bool is_value_like_v = std::is_arithmetic_v<D> || std::is_same_v<D, std::string> ||
                                        std::is_same_v<D, std::string_view> || is_vector<D>::value ||
                                        is_strmap<D>::value || is_optional<D>::value || std::is_same_v<D, Value> || is_cstr_v<D>;
template <class T>
using plain_t = std::decay_t<T>;  // also turns a string literal's array type into const char*

template <class D, class = void>
struct Describe {
  static TypeDesc get() {
    TypeDesc d;
    if constexpr (std::is_void_v<D>) d.kind = TypeDesc::Void;
    else if constexpr (std::is_pointer_v<D> && !is_cstr_v<D>) {
      d.kind = TypeDesc::Class;
      d.key = type_key<std::remove_pointer_t<D>>();
    } else if constexpr (std::is_same_v<D, bool>) d.kind = TypeDesc::Bool;
    else if constexpr (std::is_integral_v<D>) d.kind = std::is_unsigned_v<D> ? TypeDesc::UInt : TypeDesc::Int;
    else if constexpr (std::is_floating_point_v<D>) d.kind = TypeDesc::Float;
    else if constexpr (std::is_same_v<D, std::string> || std::is_same_v<D, std::string_view> || is_cstr_v<D>) d.kind = TypeDesc::Str;
    else if constexpr (std::is_same_v<D, Value> || is_strmap<D>::value) d.kind = TypeDesc::Any;
    else {
      d.kind = TypeDesc::Class;
      d.key = type_key<D>();
    }
    return d;
  }
};
template <class E, class A>
struct Describe<std::vector<E, A>, void> {
  static TypeDesc get() {
    TypeDesc d;
    d.kind = TypeDesc::Vec;
    d.elem.push_back(Describe<std::decay_t<E>>::get());
    return d;
  }
};
template <class E>
struct Describe<std::optional<E>, void> {
  static TypeDesc get() {
    TypeDesc d;
    d.kind = TypeDesc::Opt;
    d.elem.push_back(Describe<std::decay_t<E>>::get());
    return d;
  }
};
template <class T>
TypeDesc describe() {
  return Describe<plain_t<T>>::get();
}

}  // namespace detail

// ---- a script value ------------------------------------------------------------------------------------------
// A handle to a script value, kept alive for as long as it exists. Copyable. Safe to keep after its Context is gone
// (it then only holds plain values and can no longer call into the interpreter).
class Value {
 public:
  Value() {}
  explicit Value(detail::Var v) : v_(std::move(v)) {}

  bool is_nil() const { return v_.kind() == detail::Var::Nil; }
  bool is_bool() const { return v_.kind() == detail::Var::Bool; }
  bool is_int() const { return v_.kind() == detail::Var::Int; }
  bool is_float() const { return v_.kind() == detail::Var::Float; }
  bool is_string() const { return v_.kind() == detail::Var::Str; }
  bool is_array() const { return v_.kind() == detail::Var::Arr || detail::is_array_value(v_); }
  // A map with string keys: a Ruby Hash, a Lua table, a Python dict, a JavaScript plain object (as<std::map<std::string, T>>).
  bool is_map() const { return v_.kind() == detail::Var::Map || detail::is_map_value(v_); }
  std::string class_name() const { return detail::type_name_of(v_); }  // the script's name of its type
  std::string inspect() const { return detail::inspect_of(v_); }       // the script's own text for it

  // Converts to T: bool, integers (range checked), float, double, std::string, std::vector<T>, std::optional<T> (nil is
  // nullopt), Value, or a registered class by value (a copy), by reference (T&) or by pointer. Throws ConversionError.
  // A std::string_view result would dangle, so it is refused.
  template <class T>
  T as() const;

  // Calls the script method NAME on this value. Arguments are converted like bound function results: values by copy, an
  // lvalue class object by reference, an rvalue class object as a new object the script owns. Throws ScriptError (or the
  // host exception a bound function threw and nothing rescued).
  template <class... A>
  Value call(const std::string& name, A&&... args) const;

  // Calls the value itself: a Ruby Proc (its `call`), a Lua function, a Python callable. Same arguments and errors as call.
  template <class... A>
  Value execute(A&&... args) const {
    return call(std::string(), std::forward<A>(args)...);
  }

  const detail::Var& var() const { return v_; }

 private:
  detail::Var v_;
};

// ---- JSON --------------------------------------------------------------------------------------------------------
// A JSON parse or encode error. what(): "JSON: message at line L, column C" (parse) or "JSON: message" (encode).
struct JsonError : Error {
  using Error::Error;
};

namespace detail {
struct JsonDoc;  // nfcpoly.cpp
void json_ref(JsonDoc* d);
void json_unref(JsonDoc* d);
}  // namespace detail

// One node of an immutable JSON document. The document is parsed once into a compact array of 16-byte nodes and one
// buffer of string bytes (keys stored once each), reference counted: copying a Json, or passing one to a script of any
// language, shares the document and copies nothing. Nodes are read where they are asked for (`at`, `get`, `pointer`);
// value() converts a whole subtree to script values in one pass. After Context::enable_json() the class is "Json" in every
// language (docs/notes/poly.md, "JSON").
class Json {
 public:
  enum Type : unsigned char { Null, False, True, Int, Num, Str, Arr, Obj };
  Json() : doc_(nullptr), node_(0) {}  // a null
  Json(const Json& o) : doc_(o.doc_), node_(o.node_) {
    if (doc_) detail::json_ref(doc_);
  }
  Json(Json&& o) noexcept : doc_(o.doc_), node_(o.node_) { o.doc_ = nullptr; }
  Json& operator=(Json o) noexcept {
    std::swap(doc_, o.doc_);
    std::swap(node_, o.node_);
    return *this;
  }
  ~Json() {
    if (doc_) detail::json_unref(doc_);
  }

  // Parses TEXT (RFC 8259: one value, whitespace around it). Throws JsonError. A number without fraction or exponent
  // that fits 64 bits is an integer, any other number a double. Strings must be UTF-8; \u escapes are decoded (a lone
  // surrogate becomes U+FFFD). Nesting is limited to 1000 levels.
  static Json parse(std::string_view text);
  // JSON5 (json5.org): comments, trailing commas, member names without quotes, 'single-quoted' strings with JSON5's
  // escapes and line continuations, hexadecimal numbers, a leading + or a bare decimal point, Infinity and NaN.
  static Json parse_json5(std::string_view text);
  // JSON Lines (jsonlines.org): one value per line (no line break inside one), blank lines skipped, \r\n accepted. The
  // document is one array of the values; an error names the line of the input.
  static Json parse_lines(std::string_view text);

  Type type() const;
  const char* type_name() const;  // "null", "boolean", "integer", "number", "string", "array", "object"
  bool is_null() const { return type() == Null; }
  bool is_container() const { return type() == Arr || type() == Obj; }
  std::size_t size() const;                        // elements of an array, members of an object, else 0
  Json at(std::size_t i) const;                    // an array's element i (0-based); throws JsonError when out of range
  std::optional<Json> find(std::string_view key) const;  // an object's member (the last one, if the key repeats)
  Json get(std::string_view key) const;            // find(), or a JsonError naming the key
  std::string key(std::size_t i) const;            // an object's i-th key, in document order
  std::vector<std::string> keys() const;
  Json pointer(std::string_view ptr) const;        // RFC 6901: "" is this node, "/a/0/b~1c"; throws JsonError
  bool boolean() const;                            // the scalars; a wrong type throws JsonError
  long long integer() const;                       // also a whole double in range
  double number() const;                           // an integer or a double
  std::string_view string() const;                 // valid while the document lives
  std::string encode() const;                      // this node as compact JSON text (NaN, an infinity: JsonError)
  std::string encode5() const;                     // as JSON5: bare identifier names, NaN and Infinity
  Value value() const;                             // the subtree as plain values: Map, array, scalars
  std::size_t memory() const;                      // bytes held by the whole document
  bool is_root() const { return doc_ && node_ == 0; }  // the node parse() returned

 private:
  friend struct detail::JsonDoc;
  Json(detail::JsonDoc* d, std::uint32_t n);  // takes a new reference
  detail::JsonDoc* doc_;
  std::uint32_t node_;
};

// VALUE as compact JSON text: nil, booleans, integers, finite floats, strings (bytes copied, control characters and '"'
// '\\' escaped), arrays, maps (a script's dict/table/object is converted first), and Json nodes. Throws JsonError for
// anything else (a function, a host object, NaN).
std::string json_encode(const Value& value);
// Json::parse(text).value().
Value json_decode(std::string_view text);
// VALUE as compact JSON5: as json_encode, with member names that are identifiers left bare and NaN, Infinity, -Infinity.
std::string json5_encode(const Value& value);
Value json5_decode(std::string_view text);  // Json::parse_json5(text).value()
// VALUES (an array, or a Json array) as JSON Lines: each element compact on its own line, every line ending in \n.
std::string json_lines_encode(const Value& values);
Value json_lines_decode(std::string_view text);  // Json::parse_lines(text).value(): an array

// ---- ffi ---------------------------------------------------------------------------------------------------------
// An error of the ffi module (a declaration that does not parse, a missing symbol, an argument of the wrong kind).
struct FfiError : Error {
  using Error::Error;
};
// Bytes a script owns, to pass where C wants a pointer to memory it fills (FfiBuffer in scripts, ffi.buffer(n)).
struct FfiBuffer {
  std::vector<unsigned char> bytes;
};

// ---- protobuf ----------------------------------------------------------------------------------------------------
// A protobuf error: a .proto text that does not parse, an unknown type or field, a value of the wrong kind, malformed wire
// bytes. what() starts with "protobuf: ".
struct ProtoError : Error {
  using Error::Error;
};

namespace detail {
struct ProtoPool;  // nfcpoly.cpp
}

class ProtoMessage;

// A set of message and enum types read from .proto text (proto2 and proto3: messages, nested types, enums, repeated and
// packed fields, map<K, V>, oneof, optional), with no protoc and no generated code. A ProtoSchema is a handle: copies share
// the same types, and types added later are seen by every copy and by the messages already parsed. Messages convert to and
// from plain values: a map whose keys are the field names (or their JSON names), integers, floats, booleans, strings (bytes
// fields: the raw bytes), enum names, arrays for repeated fields, and maps for map fields (keys as strings) and messages.
class ProtoSchema {
 public:
  ProtoSchema();
  // Adds the types of one .proto file. Type names resolve as protoc resolves them (the innermost scope first); a type that
  // is not known yet is resolved when it is used, so files may come in any order. Throws ProtoError with the line.
  ProtoSchema& add(std::string_view proto_text);
  bool has(std::string_view type) const;  // a message type, by full name ("pkg.Outer.Inner")
  std::vector<std::string> types() const;  // the message types, in the order they were declared

  // VALUE (a map, a ProtoMessage, or a Json object) as the wire bytes of message TYPE. Fields are written in field number
  // order; a proto3 field without presence is left out when it holds its default value.
  std::string encode(std::string_view type, const Value& value) const;
  // The bytes as plain values: the fields present on the wire, in declaration order. A missing field is absent.
  Value decode(std::string_view type, std::string_view bytes) const;
  // The bytes as a ProtoMessage that reads them lazily (the bytes are copied once and then shared).
  ProtoMessage parse(std::string_view type, std::string bytes) const;
  // The proto3 JSON mapping: lowerCamelCase names, 64-bit integers as strings, bytes as base64, enums by name.
  std::string to_json(std::string_view type, std::string_view bytes) const;
  // JSON text (either field names or JSON names; 64-bit integers as numbers or strings; bytes as base64) to wire bytes.
  std::string from_json(std::string_view type, std::string_view json_text) const;

 private:
  friend class ProtoMessage;
  std::shared_ptr<detail::ProtoPool> pool_;
};

// One message of one type over immutable wire bytes, read where it is asked for. Copying one, or passing one to a script of
// any language, shares the bytes; a submessage is a view into the same bytes. After Context::enable_protobuf() the class is
// "ProtoMessage" in every language.
class ProtoMessage {
 public:
  ProtoMessage() = default;  // empty: type() is ""
  const std::string& type() const;
  bool has(std::string_view field) const;   // on the wire (a repeated or map field: at least one element)
  // A field as a plain value. A field that is absent reads as its default (0, "", false, the first enum value, [] for a
  // repeated field, {} for a map) unless it has presence (a message, proto2, `optional`, a oneof member): then nil.
  Value get(std::string_view field) const;
  std::optional<ProtoMessage> message(std::string_view field) const;  // a singular message field, as a view; nullopt if absent
  std::vector<std::string> keys() const;     // the fields present, in declaration order
  Value value() const;                       // ProtoSchema::decode of the bytes
  std::string bytes() const;                 // the wire bytes of this message
  std::string json() const;                  // ProtoSchema::to_json of the bytes
  std::size_t size() const { return len_; }  // bytes of this message
  bool is_root() const { return buf_ && off_ == 0 && len_ == buf_->size(); }  // not a view into a larger message
  ProtoSchema schema() const;

 private:
  friend class ProtoSchema;
  friend struct detail::ProtoPool;
  std::shared_ptr<detail::ProtoPool> pool_;
  std::shared_ptr<const std::string> buf_;
  std::uint32_t off_ = 0, len_ = 0;
  int msg_ = -1;
};

// ---- FlatBuffers -------------------------------------------------------------------------------------------------
// A FlatBuffers error: a schema that does not parse, an unknown type or field, a value of the wrong kind, a buffer whose
// offsets lead outside it. what() starts with "flatbuffers: ".
struct FlatError : Error {
  using Error::Error;
};

namespace detail {
struct FlatPool;  // nfcpoly.cpp
}

class FlatTable;

// Tables, structs, enums and unions read from .fbs schema text (namespace, table, struct, enum (bit_flags), union,
// root_type, file_identifier, fixed arrays in structs, field ids, deprecated, required, defaults, optional scalars
// `= null`), with no flatc and no generated code. A FlatSchema is a handle: copies share the same types. A table converts
// to and from plain values: a map whose keys are the field names, numbers, booleans, strings, enum names, arrays for
// vectors (a string for a vector of bytes when encoding), maps for structs and tables, and for a union field `u` the
// member's table under "u" with its type's name under "u_type", as flatc's JSON has them.
class FlatSchema {
 public:
  FlatSchema();
  // Adds the declarations of one .fbs text. A name resolves in the current namespace, then in the enclosing ones; one not
  // declared yet is resolved when it is used, so files may come in any order (`include` is read and skipped). Throws
  // FlatError with the line.
  FlatSchema& add(std::string_view fbs_text);
  bool has(std::string_view type) const;       // a table or struct, by full name ("ns.Monster")
  std::vector<std::string> types() const;      // the tables and structs, in declaration order
  std::string root_type() const;               // the last root_type declared ("" when none)
  // TYPE "" (in every call below) is the root type. VALUE (a map, a FlatTable, or a Json object) as a finished buffer: the
  // root offset, the file_identifier when TYPE is the root type and the schema declares one, then the tables. A scalar
  // field equal to its default is left out, as flatc's builders do; a required field that is missing is an error.
  std::string encode(std::string_view type, const Value& value) const;
  // The buffer as plain values: the fields present, in declaration order.
  Value decode(std::string_view type, std::string_view bytes) const;
  // The buffer as a FlatTable that reads it in place (the bytes are copied once and then shared).
  FlatTable parse(std::string_view type, std::string bytes) const;
  std::string to_json(std::string_view type, std::string_view bytes) const;  // flatc --json's shape: enums by name
  // JSON (or JSON5, which flatc's JSON parser accepts too: unquoted names, trailing commas, comments) to a buffer.
  std::string from_json(std::string_view type, std::string_view json_text) const;
  std::string identifier(std::string_view bytes) const;  // the 4 bytes after the root offset

 private:
  friend class FlatTable;
  std::shared_ptr<detail::FlatPool> pool_;
};

// One table of one buffer, read in place where it is asked for. Copying one, or passing one to a script of any language,
// shares the buffer; a table field is a FlatTable over the same bytes. After Context::enable_flatbuffers() the class is
// "FlatTable" in every language.
class FlatTable {
 public:
  FlatTable() = default;  // empty: type() is ""
  const std::string& type() const;
  bool has(std::string_view field) const;  // set in the buffer (a scalar equal to its default may be left out)
  // A field as a plain value: an absent scalar reads as its default (an optional scalar as nil), any other absent field
  // as nil.
  Value get(std::string_view field) const;
  std::optional<FlatTable> table(std::string_view field) const;  // a table (or union) field as a view; nullopt if absent
  std::vector<std::string> keys() const;  // the fields present, in declaration order
  Value value() const;                    // the table as plain values (FlatSchema::decode)
  std::string bytes() const;              // the buffer, when this is its root table; else the table encoded on its own
  std::string json() const;
  std::size_t size() const;               // bytes of the whole buffer
  bool is_root() const { return root_; }
  FlatSchema schema() const;

 private:
  friend class FlatSchema;
  friend struct detail::FlatPool;
  std::shared_ptr<detail::FlatPool> pool_;
  std::shared_ptr<const std::string> buf_;
  std::uint32_t pos_ = 0;  // the table's offset in the buffer
  int obj_ = -1;
  bool root_ = false;
};

namespace detail {

template <class D, class = void>
struct Conv;

template <>
struct Conv<bool> {
  static Var to(bool b) { return Var::boolean(b); }
  static bool from(const Var& v) {
    if (v.kind() == Var::Bool) return v.b();
    conversion_error(v, "true or false");
  }
};

template <class I>
struct Conv<I, std::enable_if_t<std::is_integral_v<I> && !std::is_same_v<I, bool>>> {
  static Var to(I x) {
    if constexpr (std::is_unsigned_v<I>) {
      if (static_cast<unsigned long long>(x) > static_cast<unsigned long long>(std::numeric_limits<long long>::max()))
        range_error("integer does not fit the script's integer type");
    }
    return Var::integer(static_cast<long long>(x));
  }
  static I from(const Var& v) {
    long long i;
    if (v.kind() == Var::Int) {
      i = v.i();
    } else if (v.kind() == Var::Float && v.d() >= -9.2e18 && v.d() <= 9.2e18 &&
               v.d() == static_cast<double>(static_cast<long long>(v.d()))) {
      i = static_cast<long long>(v.d());  // 5.0 is losslessly the integer 5 (Lua's 10 / 2, Python's 10 / 2)
    } else {
      conversion_error(v, "integer");
    }
    if constexpr (std::is_signed_v<I>) {
      if (i < static_cast<long long>(std::numeric_limits<I>::min()) ||
          i > static_cast<long long>(std::numeric_limits<I>::max()))
        range_error("integer out of range for the requested C++ type");
    } else {
      if (i < 0 || static_cast<unsigned long long>(i) > static_cast<unsigned long long>(std::numeric_limits<I>::max()))
        range_error("integer out of range for the requested C++ type");
    }
    return static_cast<I>(i);
  }
};

template <class F>
struct Conv<F, std::enable_if_t<std::is_floating_point_v<F>>> {
  static Var to(F x) { return Var::real(static_cast<double>(x)); }
  static F from(const Var& v) {
    if (v.kind() == Var::Float) return static_cast<F>(v.d());
    if (v.kind() == Var::Int) return static_cast<F>(v.i());
    conversion_error(v, "number");
  }
};

template <>
struct Conv<std::string> {
  static Var to(const std::string& s) { return Var::string(s); }
  static std::string from(const Var& v) {
    if (v.kind() != Var::Str) conversion_error(v, "string");
    return v.s();
  }
};

// The view points into the Var holding the argument: valid during the call, so for parameters of bound functions only.
template <>
struct Conv<std::string_view> {
  static Var to(std::string_view s) { return Var::string(std::string(s)); }
  static std::string_view from(const Var& v) {
    if (v.kind() != Var::Str) conversion_error(v, "string");
    return std::string_view(v.s());
  }
};

template <class C>
struct Conv<C, std::enable_if_t<is_cstr_v<C>>> {
  static Var to(const char* s) { return s ? Var::string(std::string(s)) : Var(); }
  static const char* from(const Var& v) {  // valid during the call, like string_view
    if (v.kind() != Var::Str) conversion_error(v, "string");
    return v.s().c_str();
  }
};

template <>
struct Conv<Value> {
  static Var to(const Value& v) { return v.var(); }
  static Value from(const Var& v) { return Value(v); }
};

template <class T>
Var value_of_copy(Impl* impl, const T& x);
template <class D>
D from_var(const Var& v);

template <class T>
struct Conv<std::optional<T>> {
  static Var to(Impl* impl, const std::optional<T>& o) { return o ? value_of_copy<T>(impl, *o) : Var(); }
  static std::optional<T> from(const Var& v) {
    if (v.kind() == Var::Nil) return std::nullopt;
    return std::optional<T>(from_var<T>(v));
  }
};

template <class T, class A>
struct Conv<std::vector<T, A>> {
  static Var to(Impl* impl, const std::vector<T, A>& xs) {
    std::vector<Var> out;
    out.reserve(xs.size());
    for (const T& x : xs) out.push_back(value_of_copy<T>(impl, x));
    return Var::array(std::move(out));
  }
  static std::vector<T, A> from(const Var& v) {
    Var d = deep(v);
    if (d.kind() != Var::Arr) conversion_error(d, "array");
    std::vector<T, A> out;
    out.reserve(d.a().size());
    for (const Var& e : d.a()) out.push_back(from_var<T>(e));
    return out;
  }
};

template <class M>
struct Conv<M, std::enable_if_t<is_strmap<M>::value>> {
  using T = typename M::mapped_type;
  static Var to(Impl* impl, const M& m) {
    std::vector<std::string> keys;
    std::vector<Var> vals;
    keys.reserve(m.size());
    vals.reserve(m.size());
    for (const auto& kv : m) {
      keys.push_back(kv.first);
      vals.push_back(value_of_copy<T>(impl, kv.second));
    }
    return Var::map(std::move(keys), std::move(vals));
  }
  static M from(const Var& v) {
    Var d = deep(v);
    if (d.kind() != Var::Map) conversion_error(d, "map");
    M out;
    for (std::size_t k = 0; k < d.keys().size(); ++k) out[d.keys()[k]] = from_var<T>(d.a()[k]);
    return out;
  }
};

// ---- registered classes ----------------------------------------------------------------------------------------
template <class T>
T* object_ptr(const Var& v, bool allow_nil) {
  if (allow_nil && v.kind() == Var::Nil) return nullptr;
  if (v.kind() == Var::Obj && v.ci()->key == type_key<T>()) return static_cast<T*>(v.ptr());
  conversion_error(v, class_name_hint(type_key<T>()).c_str());
  return nullptr;  // not reached
}

template <class T>
Var wrap_ref(Impl* impl, T* p) {
  ClassInfo* ci = find_class(impl, type_key<T>());
  if (!ci) unregistered_class(type_key<T>());
  return Var::object(ci, const_cast<std::remove_cv_t<T>*>(p), nullptr);
}
template <class T>
Var wrap_new(Impl* impl, T* p) {  // takes ownership of p
  ClassInfo* ci = find_class(impl, type_key<T>());
  if (!ci) {
    delete p;
    unregistered_class(type_key<T>());
  }
  Owned* o = new Owned{p, &delete_object<T>, 1};
  Var v = Var::object(ci, p, o);
  owned_unref(o);
  return v;
}

template <class D>
Var value_of_copy(Impl* impl, const D& x) {
  if constexpr (is_value_like_v<D>) {
    if constexpr (is_vector<D>::value || is_strmap<D>::value || is_optional<D>::value) return Conv<D>::to(impl, x);
    else return Conv<D>::to(x);
  } else {
    return wrap_new<D>(impl, new D(x));
  }
}

template <class D>
D from_var(const Var& v) {
  if constexpr (is_value_like_v<D>) {
    static_assert(!std::is_same_v<D, std::string_view> && !is_cstr_v<D>,
                  "a view into the script's string would dangle; use std::string");
    return Conv<D>::from(v);
  } else {
    return D(*object_ptr<D>(v, false));
  }
}

// A script value for a host value of any type: values by copy, class objects by reference (lvalue or pointer) or as a
// new object the script owns (rvalue).
template <class T>
Var to_var(Impl* impl, T&& x) {
  using D = plain_t<T>;
  if constexpr (std::is_void_v<D>) {
    return Var();
  } else if constexpr (std::is_pointer_v<D> && !is_cstr_v<D>) {
    using P = std::remove_cv_t<std::remove_pointer_t<D>>;
    return x ? wrap_ref<P>(impl, x) : Var();
  } else if constexpr (is_value_like_v<D>) {
    if constexpr (is_vector<D>::value || is_strmap<D>::value || is_optional<D>::value) return Conv<D>::to(impl, x);
    else return Conv<D>::to(x);
  } else if constexpr (std::is_lvalue_reference_v<T>) {
    return wrap_ref<D>(impl, &x);
  } else {
    return wrap_new<D>(impl, new D(std::forward<T>(x)));
  }
}

// An argument of a bound function. T& and const T& (class types) refer to the object in the script's wrapper; T* likewise,
// nil giving nullptr; everything else is converted by value.
template <class A>
decltype(auto) arg_from(const Var& v) {
  using D = plain_t<A>;
  if constexpr (std::is_pointer_v<D> && !is_cstr_v<D>) {
    return object_ptr<std::remove_pointer_t<D>>(v, true);
  } else if constexpr (std::is_lvalue_reference_v<A> && !is_value_like_v<D>) {
    return static_cast<A>(*object_ptr<D>(v, false));
  } else if constexpr (std::is_same_v<D, std::string_view> || is_cstr_v<D>) {
    return Conv<D>::from(v);
  } else {
    return from_var<D>(v);
  }
}

// ---- callables -------------------------------------------------------------------------------------------------
template <class F, class = void>
struct fn_sig;
template <class R, class... A>
struct fn_sig<R(A...), void> {
  using tag = Tag<R, A...>;
};
template <class R, class... A>
struct fn_sig<R (*)(A...), void> : fn_sig<R(A...)> {};
template <class R, class... A>
struct fn_sig<R (*)(A...) noexcept, void> : fn_sig<R(A...)> {};
template <class C, class R, class... A>
struct fn_sig<R (C::*)(A...) const, void> : fn_sig<R(A...)> {};
template <class C, class R, class... A>
struct fn_sig<R (C::*)(A...) const noexcept, void> : fn_sig<R(A...)> {};
template <class C, class R, class... A>
struct fn_sig<R (C::*)(A...), void> : fn_sig<R(A...)> {};
template <class C, class R, class... A>
struct fn_sig<R (C::*)(A...) noexcept, void> : fn_sig<R(A...)> {};
template <class F>
struct fn_sig<F, std::void_t<decltype(&F::operator())>> : fn_sig<decltype(&F::operator())> {};

// Self: the first parameter of F is the script's receiver, the others come from the arguments.
template <bool Self, class F, class R, class... A>
class FnCallable final : public Callable {
 public:
  FnCallable(F f, int min_args) : f_(std::move(f)), min_(min_args) {}
  int arity() const override { return static_cast<int>(sizeof...(A)) - (Self ? 1 : 0); }
  int min_arity() const override { return min_ < 0 || min_ > arity() ? arity() : min_; }
  bool wants_self() const override { return Self; }
  Var invoke(const Var* self, const Var* args) override { return call(self, args, std::index_sequence_for<A...>{}); }
  bool signature(Sig& s) const override {
    s.result = describe<R>();
    (s.params.push_back(describe<A>()), ...);
    return true;
  }

 private:
  template <std::size_t I>
  static const Var& pick(const Var* self, const Var* args) {
    if constexpr (Self) {
      if constexpr (I == 0) return *self;
      else return args[I - 1];
    } else {
      return args[I];
    }
  }
  template <std::size_t... I>
  Var call(const Var* self, const Var* args, std::index_sequence<I...>) {
    if constexpr (std::is_void_v<R>) {
      f_(arg_from<A>(pick<I>(self, args))...);
      return Var();
    } else {
      return to_var<R>(impl, f_(arg_from<A>(pick<I>(self, args))...));
    }
  }
  F f_;
  int min_;
};

template <bool Self, class F, class R, class... A>
std::unique_ptr<Callable> make_callable_impl(Impl* impl, F f, int min_args, Tag<R, A...>*) {
  std::unique_ptr<Callable> c(new FnCallable<Self, F, R, A...>(std::move(f), min_args));
  c->impl = impl;
  return c;
}
template <bool Self, class F>
std::unique_ptr<Callable> make_callable(Impl* impl, F f, int min_args = -1) {
  using S = fn_sig<std::decay_t<F>>;
  return make_callable_impl<Self>(impl, std::move(f), min_args, static_cast<typename S::tag*>(nullptr));
}

template <class C, class R, class... A>
auto member_lambda(R (C::*m)(A...)) {
  return [m](C& self, A... a) -> R { return (self.*m)(static_cast<A&&>(a)...); };
}
template <class C, class R, class... A>
auto member_lambda(R (C::*m)(A...) const) {
  return [m](const C& self, A... a) -> R { return (self.*m)(static_cast<A&&>(a)...); };
}
template <class C, class R, class... A>
auto member_lambda(R (C::*m)(A...) noexcept) {
  return [m](C& self, A... a) -> R { return (self.*m)(static_cast<A&&>(a)...); };
}
template <class C, class R, class... A>
auto member_lambda(R (C::*m)(A...) const noexcept) {
  return [m](const C& self, A... a) -> R { return (self.*m)(static_cast<A&&>(a)...); };
}

// The constructor of a bound class: builds a T from the arguments and returns it as a new object the script owns.
template <class T, class... A>
class CtorCallable : public Callable {
 public:
  int arity() const override { return static_cast<int>(sizeof...(A)); }
  Var invoke(const Var*, const Var* args) override { return make(args, std::index_sequence_for<A...>{}); }
  bool signature(Sig& s) const override {
    s.result = describe<T>();
    (s.params.push_back(describe<A>()), ...);
    return true;
  }

 private:
  template <std::size_t... I>
  Var make(const Var* args, std::index_sequence<I...>) {
    return wrap_new<T>(impl, new T(arg_from<A>(args[I])...));
  }
};

}  // namespace detail

// ---- registering a C++ class ----------------------------------------------------------------------------------
template <class T>
class ClassBuilder {
 public:
  // Name.new(args...) constructs a T the script owns. Without ctor() the class has no constructor.
  template <class... A>
  ClassBuilder& ctor() {
    std::unique_ptr<detail::Callable> c(new detail::CtorCallable<T, A...>);
    c->impl = impl_;
    detail::declare_ctor(impl_, ci_, std::move(c));
    return *this;
  }
  // A member function: obj.name(args...). Overloaded members need a cast: static_cast<R (T::*)(A...)>(&T::f).
  template <class M>
  ClassBuilder& method(const std::string& name, M m) {
    detail::declare_method(impl_, ci_, name, detail::make_callable<true>(impl_, detail::member_lambda(m)));
    return *this;
  }
  // A function whose first parameter is the object (T&, const T& or T*): obj.name(args...). With min_args >= 0 a script
  // may leave out trailing arguments down to that many (after the object): they arrive as nil, so those parameters are
  // std::optional<T> or Value (Go: the function is variadic in them, `obj.Name(a, opt ...any)`).
  template <class F>
  ClassBuilder& method_fn(const std::string& name, F f, int min_args = -1) {
    detail::declare_method(impl_, ci_, name, detail::make_callable<true>(impl_, std::move(f), min_args));
    return *this;
  }
  // obj.name reads a value that GET computes from the object (the first parameter, no others), obj.name = v calls SET (the
  // object and the value) when there is one. Like field(), but for a value that is not a member (a computed property).
  template <class G>
  ClassBuilder& property_fn(const std::string& name, G get) {
    detail::declare_prop(impl_, ci_, name, detail::make_callable<true>(impl_, std::move(get)), nullptr);
    return *this;
  }
  template <class G, class S>
  ClassBuilder& property_fn(const std::string& name, G get, S set) {
    detail::declare_prop(impl_, ci_, name, detail::make_callable<true>(impl_, std::move(get)),
                         detail::make_callable<true>(impl_, std::move(set)));
    return *this;
  }
  // obj.name reads the member, obj.name = v writes it (not for const members). A member of a registered class type is
  // shared by reference with its owner; any other type is copied.
  template <class M>
  ClassBuilder& field(const std::string& name, M T::*p) {
    using V = std::remove_cv_t<M>;
    std::unique_ptr<detail::Callable> get, set;
    if constexpr (detail::is_value_like_v<V>) {
      get = detail::make_callable<true>(impl_, [p](const T& s) -> V { return s.*p; });
      if constexpr (!std::is_const_v<M> && std::is_copy_assignable_v<V>)
        set = detail::make_callable<true>(impl_, [p](T& s, V v) { s.*p = std::move(v); });
    } else {
      get = detail::make_callable<true>(impl_, [p](T& s) -> V& { return s.*p; });
      if constexpr (!std::is_const_v<M> && std::is_copy_assignable_v<V>)
        set = detail::make_callable<true>(impl_, [p](T& s, const V& v) { s.*p = v; });
    }
    detail::declare_prop(impl_, ci_, name, std::move(get), std::move(set));
    return *this;
  }

 private:
  friend class Context;
  ClassBuilder(detail::Impl* impl, detail::ClassInfo* ci) : impl_(impl), ci_(ci) {}
  detail::Impl* impl_;
  detail::ClassInfo* ci_;
};

// ---- the context -----------------------------------------------------------------------------------------------
class Context {
 public:
  Context();
  ~Context();
  Context(const Context&) = delete;
  Context& operator=(const Context&) = delete;

  // The languages eval accepts: the backends linked into the program ("ruby" (alias "mruby"), "lua", "python", "js", "go"). A
  // language's interpreter is started on its first use; everything declared before that is replayed into it.
  static std::vector<std::string> languages();

  // ---- sharing host things with scripts (every language sees them) ----
  // Registers T under a script class NAME (a constant such as "Vec3"). A class must be registered before an object of it
  // is bound or crosses the boundary. Subclassing in C++ is not tracked: a Derived is not accepted as a Base.
  template <class T>
  ClassBuilder<T> def_class(const std::string& name) {
    static_assert(!std::is_const_v<T> && !detail::is_value_like_v<T> && std::is_class_v<T>,
                  "def_class<T>: T must be a class type that is not converted by value");
    detail::ClassInfo* ci = detail::declare_class(impl(), detail::type_key<T>(), name);
    return ClassBuilder<T>(impl(), ci);
  }

  // A script sees `name` as a global: a registered class object is the object itself (the same wrapper on every read,
  // the object must outlive the context); an arithmetic or std::string variable is read live and can be written back
  // (Ruby: `self.name = v`; Lua: `name = v`; Python: `name = v` at the top level; Go: a package variable that is copied at
  // the boundaries of an evaluation and of a host call, docs/notes/poly.md). NAME is a lower-case identifier.
  template <class T>
  Context& bind(const std::string& name, T& obj) {
    using D = std::remove_cv_t<T>;
    if constexpr (detail::is_value_like_v<D>) {
      static_assert(std::is_arithmetic_v<D> || std::is_same_v<D, std::string>,
                    "bind: arithmetic, std::string or a registered class object; use set() for other values");
      T* p = &obj;
      std::unique_ptr<detail::Callable> get = detail::make_callable<false>(impl(), [p]() -> D { return *p; });
      std::unique_ptr<detail::Callable> set;
      if constexpr (!std::is_const_v<T>) set = detail::make_callable<false>(impl(), [p](D v) { *p = std::move(v); });
      detail::declare_variable(impl(), name, std::move(get), std::move(set));
    } else {
      static_assert(!std::is_const_v<T>, "bind: a const class object cannot be shared (scripts can call any method)");
      detail::declare_value(impl(), name, detail::wrap_ref<D>(impl(), &obj));
    }
    return *this;
  }

  // A script sees `name` as a global holding a copy of VALUE (a class object is copied into a new script-owned object;
  // a Value is shared if it belongs to the same language and copied by value otherwise).
  template <class T>
  Context& set(const std::string& name, T&& value) {
    detail::declare_value(impl(), name, detail::value_of_copy<detail::plain_t<T>>(impl(), value));
    return *this;
  }

  // A script can call `name(args...)`. F is a function, function pointer, lambda or other callable with one
  // non-template call operator. Parameters: values by copy, registered classes by T&, const T& or T* (the script's
  // object), results likewise (T& and T* are shared, a T is a new script-owned object). Exact arity, or min_args..arity
  // when min_args >= 0 (trailing arguments left out are nil).
  template <class F>
  Context& bind_fn(const std::string& name, F f, int min_args = -1) {
    detail::declare_fn(impl(), name, detail::make_callable<false>(impl(), std::move(f), min_args));
    return *this;
  }

  // ---- evaluation ----
  // Runs CODE and returns its value: Ruby the last expression, Python the last expression statement, Go the last statement
  // when it is an expression, Lua the chunk's `return` value (a source that is a single expression is returned as is).
  // Globals persist between calls; Ruby's top-level locals do too, and Go's top-level declarations.
  Value eval_value(std::string_view language, std::string_view code) {
    return Value(detail::eval_in(impl(), language, code));
  }
  template <class R>
  R eval(std::string_view language, std::string_view code) {
    static_assert(!std::is_reference_v<R> && !(std::is_pointer_v<R> && !detail::is_cstr_v<R>),
                  "eval<R>: a reference or pointer into a script object would dangle once the result Value is gone; "
                  "use eval_value() and keep the Value, or eval<T> for a copy");
    if constexpr (std::is_void_v<R>) {
      eval_value(language, code);
    } else {
      return eval_value(language, code).template as<R>();
    }
  }
  void eval_void(std::string_view language, std::string_view code) { eval_value(language, code); }

  // Registers class Json (above) and binds `json`, an object with decode(text) (plain values: maps and arrays),
  // parse(text) (a Json document, read lazily and shared between the languages without copying) and encode(value), in every
  // language: json.decode(s) in Ruby, Lua, Python and JavaScript, json.Decode(s) in Go. Python's own `json` module is
  // shadowed in the globals until a script imports it. docs/notes/poly.md, "JSON".
  Context& enable_json();

  // Binds `ffi`, LuaJIT's ffi.cdef without the cdata: C prototypes declared at run time and called directly (x86-64 System V),
  // no compiler involved (lib/ffi/nfcffi_cdef.hpp). In every language (Go: capitalized):
  //   ffi.cdef("size_t strlen(const char *); double ldexp(double, int);")
  //   ffi.call("strlen", ["abc"])                  -- a function of the program or a library it loaded (dlsym RTLD_DEFAULT)
  //   lib = ffi.load("m"); lib.call("cbrt", [27])  -- dlopen: a path, or a short name (libm.so.6)
  //   buf = ffi.buffer(64)                         -- bytes for C to fill: buf.string(), buf.get(i), buf.set(i, b), buf.size()
  //   ffi.string(address, len)                     -- the bytes at an address (len omitted: up to the NUL)
  // Arguments: integers, floats, booleans, strings (a NUL-terminated copy for the call), nil (NULL), an FfiBuffer, or an
  // integer address for a pointer. Results: integers, floats, booleans, a string for char *, an integer address for another
  // pointer, nil for NULL. No structs by value. A parameter declared as a function pointer takes a script function (a
  // callback): `ffi.cdef("void qsort(void *, size_t, size_t, int (*)(const void *, const void *));")`, then
  // `ffi.call("qsort", [buf, n, size, function(a, b) ... end])`. Those calls compile a wrapper with nfcxx (nfcffi), which
  // needs set_ffi_callback_hook (below) to be registered: lib/ffi/nfcffi_poly.cpp does it when it is linked. Nothing checks a
  // declaration against the function: a wrong prototype is a wrong call, as in C. docs/notes/poly.md, "ffi".
  Context& enable_ffi();

  // The compiler of the callbacks of ffi.cdef, called for a call of a function with a function-pointer parameter: CDEF is
  // the text ffi.cdef read so far, NAME the function, ARGS its arguments as the script gave them (an integer for a pointer
  // is its address; an FfiBuffer is passed as its address). It returns the result: an integer, a float, nil (void or NULL),
  // or an integer address for a pointer. nfcffi's registration is static (lib/ffi/nfcffi_poly.cpp); a host without it gets an
  // FfiError when it calls such a function.
  using FfiCallbackHook = Value (*)(const std::string& cdef, const std::string& name, const std::vector<Value>& args);
  static void set_ffi_callback_hook(FfiCallbackHook hook);

  // Registers class ProtoMessage (above) and binds `protobuf`, a module object over SCHEMA (shared: types the host adds to
  // it later are seen by the scripts, and the other way round). In every language (Go: capitalized):
  //   protobuf.add(proto_text)            -- declare types; protobuf.has(type), protobuf.types()
  //   bytes = protobuf.encode(type, v)    -- a map (or a ProtoMessage, or a Json object) to wire bytes
  //   protobuf.decode(type, bytes)        -- wire bytes to plain values
  //   m = protobuf.parse(type, bytes)     -- a ProtoMessage, read lazily: m.get(f), m.has(f), m.keys(), m.value(), m.bytes(),
  //                                          m.json(), m.type(), m.size(); a message field comes back as another ProtoMessage
  //   protobuf.to_json(type, bytes), protobuf.from_json(type, text)
  // Wire bytes are a string: bytes in Python, a Uint8Array in JavaScript when they are not UTF-8 text. docs/notes/poly.md,
  // "protobuf".
  Context& enable_protobuf(ProtoSchema schema = ProtoSchema());

  // Registers class FlatTable (above) and binds `flatbuffers`, a module object over SCHEMA (shared with the host), in every
  // language (Go: capitalized):
  //   flatbuffers.add(fbs_text)              -- declare types; flatbuffers.has(type), flatbuffers.types(), flatbuffers.root_type()
  //   buf = flatbuffers.encode(type, v)      -- a map (or a FlatTable, or a Json object) to a buffer; type "" is the root type
  //   flatbuffers.decode(type, buf)          -- a buffer to plain values
  //   t = flatbuffers.parse(type, buf)       -- a FlatTable read in place: t.get(f), t.has(f), t.keys(), t.value(), t.bytes(),
  //                                             t.json(), t.type(), t.size(); a table field comes back as another FlatTable
  //   flatbuffers.to_json(type, buf), flatbuffers.from_json(type, text), flatbuffers.identifier(buf)
  // A buffer is a string (bytes in Python, a Uint8Array in JavaScript when it is not UTF-8 text). docs/notes/poly.md,
  // "FlatBuffers".
  Context& enable_flatbuffers(FlatSchema schema = FlatSchema());

  detail::Impl* impl() const { return p_.get(); }  // for the language-specific accessors (nfcpoly_rb.hpp, ...)

 private:
  std::unique_ptr<detail::Impl> p_;
};

// ---- Value templates -------------------------------------------------------------------------------------------
template <class T>
T Value::as() const {
  using D = detail::plain_t<T>;
  if constexpr (std::is_pointer_v<D> && !detail::is_cstr_v<D>) {
    return detail::object_ptr<std::remove_pointer_t<D>>(v_, true);
  } else if constexpr (std::is_lvalue_reference_v<T> && !detail::is_value_like_v<D>) {
    return *detail::object_ptr<D>(v_, false);
  } else {
    static_assert(!std::is_reference_v<T>, "Value::as<T&>: only for registered classes");
    return detail::from_var<D>(v_);
  }
}

template <class... A>
Value Value::call(const std::string& name, A&&... args) const {
  detail::Impl* impl = detail::impl_for(v_);
  (void)impl;  // unused when there are no arguments
  std::vector<detail::Var> argv;
  argv.reserve(sizeof...(A));
  (argv.push_back(detail::to_var<A>(impl, std::forward<A>(args))), ...);
  return Value(detail::call_in(v_, name, argv));
}

}  // namespace nfcpoly
