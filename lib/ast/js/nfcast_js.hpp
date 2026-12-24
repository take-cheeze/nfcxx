// nfcast-js: an embeddable interpreter for a JavaScript subset (docs/notes/nfcast-js.md).
//
// Source is compiled to bytecode that runs on heap frames: a JavaScript call never uses the C stack, so recursion depth is a
// count (State::max_depth), not the target's stack size. Plain C++17 with no exceptions, threads or setjmp. Values are tagged;
// collectable objects live in one heap with a precise mark-and-sweep collector that runs only at the evaluator's safe points.
//
// Not thread safe: one State is used by one thread at a time.
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace nfcast {
namespace js {

struct GcObj;
struct State;
struct StateImpl;

// T_UNINIT is internal (a binding in its temporal dead zone, an array hole); a script never sees it.
enum Tag : std::uint8_t { T_UNINIT = 0, T_UNDEF, T_NULL, T_BOOL, T_NUM, T_STR, T_SYM, T_OBJ, T_CELL, T_BIGINT };

struct Value {
  Tag t;
  union {
    bool b;
    double n;
    GcObj* p;
  };
  Value() : t(T_UNDEF), n(0) {}
  static Value uninit() {
    Value v;
    v.t = T_UNINIT;
    return v;
  }
  static Value undefined() { return Value(); }
  static Value null() {
    Value v;
    v.t = T_NULL;
    return v;
  }
  static Value boolean(bool x) {
    Value v;
    v.t = T_BOOL;
    v.b = x;
    return v;
  }
  static Value number(double x) {
    Value v;
    v.t = T_NUM;
    v.n = x;
    return v;
  }
  bool is_uninit() const { return t == T_UNINIT; }
  bool is_undefined() const { return t == T_UNDEF; }
  bool is_null() const { return t == T_NULL; }
  bool is_nullish() const { return t == T_UNDEF || t == T_NULL; }
  bool is_bool() const { return t == T_BOOL; }
  bool is_number() const { return t == T_NUM; }
  bool is_string() const { return t == T_STR; }
  bool is_object() const { return t == T_OBJ; }
};

// What a host sees of a value (State::kind). Array and Function are objects too.
enum class Kind { Undefined, Null, Bool, Number, String, Symbol, Object, Array, Function };

// The arguments of a native call.
struct CallArgs {
  Value this_val;
  const Value* argv = nullptr;
  int argc = 0;
  Value new_target;  // undefined unless called by `new` (or `super(...)`): then the constructor `new` was applied to
  Value operator[](int k) const { return k < argc ? argv[k] : Value(); }
  bool is_construct() const { return !new_target.is_undefined(); }
};

// What a native function returns: a value, or an error it raised with State::error / State::raise (or one a State call it
// made left pending).
struct NRes {
  enum K : std::uint8_t { Ret, Err } k;
  Value v;
  static NRes ret(Value x = Value()) { return NRes{Ret, x}; }
  static NRes err() { return NRes{Err, Value()}; }
};

typedef NRes (*NativeFn)(State& S, const CallArgs& a, void* data);

// The class of a host object (State::host_object). It must outlive the State: finalize runs for every object left when the
// State goes.
struct HostClass {
  const char* name = "Host";
  virtual ~HostClass() {}
  // Values the host data keeps alive: call S.mark(v) for each.
  virtual void trace(State& S, void* data);
  // The object is unreachable and freed.
  virtual void finalize(void* data);
};

// The outcome of running JavaScript.
struct Result {
  enum Status { Done, Error } status = Done;
  Value value;           // Done: the value (a script's last expression statement, a call's return); Error: what was thrown
  std::string exc_type;  // Error: the error's name ("TypeError"); empty when a non-Error value was thrown
  std::string message;   // Error: its message, or the thrown value as a string
  std::string stack;     // Error: "    at FUNC (FILE:LINE)" lines, innermost first, of where an Error object was made
  bool parse_error = false;  // Error: exec refused the source, and none of it ran
  bool ok() const { return status == Done; }
};

// A pinned value: a GC root while it lives.
class Ref {
 public:
  Ref() {}
  Ref(State& S, Value v);
  Ref(const Ref& r);
  Ref& operator=(const Ref& r);
  ~Ref();
  Value get() const;
  void set(Value v);

 private:
  State* S_ = nullptr;
  int slot_ = -1;
};

struct State {
  State();
  ~State();
  State(const State&) = delete;
  State& operator=(const State&) = delete;

  // ---- running ----
  // Runs a script against the global object. A value the host keeps across this call (or any other that runs JavaScript)
  // must be pinned: a collection may run.
  // A new global object with built-ins of its own in the same heap; its number. enter_realm(N) makes it the one that exec,
  // global(), object() and the rest work in, until the realm returned (the one before) is entered again. The first is 0.
  int create_realm();
  int enter_realm(int realm);
  Result exec(std::string_view src, std::string_view filename = "<script>");
  Result call(Value fn, Value this_val, const std::vector<Value>& args);
  // Loads, links and evaluates the module SPECIFIER names (as imported from REFERRER) and what it imports, through
  // module_loader; jobs run before it returns. An error is the module's, or the first of a failed load.
  Result exec_module(const std::string& specifier, const std::string& referrer = "");
  // Gives the source of a module and the NAME it is cached under (the referrer of its own imports); false when there is
  // none. Without a loader every import fails.
  std::function<bool(const std::string& specifier, const std::string& referrer, std::string& name, std::string& source)> module_loader;
  Result construct(Value fn, const std::vector<Value>& args);
  // Runs the promise jobs that are queued (exec and call do it before they return, unless jobs_on_return is off).
  void run_jobs();
  // A full collection.
  void collect();

  // ---- values ----
  Value str(std::string_view utf8);
  Value object();
  Value array(const std::vector<Value>& items = {});
  Value native(std::string_view name, NativeFn fn, void* data = nullptr, int length = 0);
  // A new ArrayBuffer of SIZE bytes, copied from BYTES when it is not null.
  Value array_buffer(const void* bytes, std::size_t size);
  // The bytes an ArrayBuffer, typed array or DataView covers now (null for other values and detached buffers). They stay
  // where they are until JavaScript runs again (a resize may move them).
  std::uint8_t* buffer_bytes(Value v, std::size_t* size, int* bytes_per_element = nullptr);
  // Detaches an ArrayBuffer (its bytes are freed, its views become empty); false when V is not one.
  bool detach_buffer(Value v);
  // PROTO: the object's prototype; Object.prototype when it is not an object.
  Value host_object(HostClass* cls, void* data, Value proto = Value());
  void* host_data(Value v);  // null when V is not a host object
  HostClass* host_class(Value v);
  Value global();

  Kind kind(Value v);
  std::string str_utf8(Value v);  // a string's text as UTF-8; empty for other values
  std::size_t length(Value v);    // an array's length, a string's (UTF-16 units); 0 for others
  bool truthy(Value v);
  bool strict_equal(Value a, Value b);
  // An object like {} or JSON.parse's: no exotic kind (Map, Date, Proxy, a host object ...), and its prototype is null or
  // an object without a prototype of its own (Object.prototype).
  bool plain_object(Value v);

  // ---- operations that may run JavaScript (getters, toString) ----
  // Each returns false when it threw: the error stays pending. A native then returns NRes::err(); a host outside a native
  // takes it with take_error().
  bool get(Value obj, std::string_view name, Value* out);
  bool set(Value obj, std::string_view name, Value v);
  // Defines an own data property, past setters and "__proto__".
  bool define(Value obj, std::string_view name, Value v, bool enumerable = true);
  bool get_index(Value obj, std::uint32_t i, Value* out);
  bool set_index(Value obj, std::uint32_t i, Value v);
  bool to_string(Value v, std::string* out);  // String(v), UTF-8
  bool to_number(Value v, double* out);
  // The own enumerable string keys of an object, in property order; none, and an error pending, when a proxy's trap throws.
  std::vector<std::string> keys(Value obj);
  // The pending error as a Result (status Error), cleared; Done when none is pending.
  Result take_error();

  // ---- globals ----
  Value get_global(std::string_view name);  // undefined when unset
  void set_global(std::string_view name, Value v);

  // ---- errors, for natives ----
  // Throws a new TYPE ("TypeError", "RangeError", "Error", ...) and returns NRes::err().
  NRes error(std::string_view type, std::string_view msg);
  // Throws V.
  NRes raise(Value v);

  // ---- GC ----
  void mark(Value v);  // for HostClass::trace
  int pin(Value v);
  void unpin(int slot);
  Value pinned(int slot);
  void set_pinned(int slot, Value v);

  // ---- host sinks and limits ----
  std::function<void(std::string_view)> out;  // console.log / print; default stdout
  std::function<void(std::string_view)> err;  // console.error / console.warn; default stderr
  // A promise job (or queueMicrotask callback) that threw; default: a line on err.
  std::function<void(const Result&)> job_error;
  int max_depth = 2000;                       // JavaScript frames (RangeError past it)
  std::size_t stack_slots = 1 << 16;          // values on the evaluator's stack, fixed when the State first runs
  // Bytes of the C stack the State may use below where the host entered it: what the parser and the compiler recurse on,
  // and JavaScript called from C (a getter or valueOf reached from a helper, a native's callback). Past it the program
  // gets a SyntaxError ("Too much nesting") or a RangeError, not a crash. The default fits a 256 KiB stack.
  std::size_t max_c_stack = 192 * 1024;
  bool gc_stress = false;                     // collect at every safe point
  bool jobs_on_return = true;                 // exec and call run the queued promise jobs before they return; false: only run_jobs does

  struct Stats {
    std::uint64_t collections = 0, frees = 0, live = 0;
  } stats;

  StateImpl* I;
};

}  // namespace js
}  // namespace nfcast
