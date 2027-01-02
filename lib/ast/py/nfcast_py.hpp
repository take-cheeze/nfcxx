// nfcast-py: an embeddable interpreter for a Python subset (docs/notes/nfcast-py.md).
//
// Source is compiled to bytecode that runs on heap frames: no Python call, generator or suspension uses the C stack, so a
// native function can suspend the whole Python call chain (Result::Suspended) and the host continues it later with
// resume(), on any target (no threads, no ucontext, no setjmp, no C++ exceptions). Values are tagged; collectable objects
// live in one heap with a precise mark-and-sweep collector that runs only at the evaluator's safe points.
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
namespace py {

struct Obj;
struct Str;
struct Task;
struct State;
struct HostClass;

// T_NULL is the internal "unbound" marker of a local slot; a script never sees it.
enum Tag : std::uint8_t { T_NULL = 0, T_NONE, T_BOOL, T_INT, T_FLOAT, T_OBJ };

struct Value {
  Tag t;
  union {
    std::int64_t i;
    double d;
    Obj* o;
  };
  Value() : t(T_NONE), i(0) {}
  static Value null() {
    Value v;
    v.t = T_NULL;
    return v;
  }
  static Value none() { return Value(); }
  static Value boolean(bool b) {
    Value v;
    v.t = T_BOOL;
    v.i = b;
    return v;
  }
  static Value integer(std::int64_t n) {
    Value v;
    v.t = T_INT;
    v.i = n;
    return v;
  }
  static Value number(double x) {
    Value v;
    v.t = T_FLOAT;
    v.d = x;
    return v;
  }
  static Value object(Obj* p) {
    Value v;
    v.t = T_OBJ;
    v.o = p;
    return v;
  }
  bool is_null() const { return t == T_NULL; }
  bool is_none() const { return t == T_NONE; }
  bool is_obj() const { return t == T_OBJ; }
  bool is_int() const { return t == T_INT || t == T_BOOL; }  // bool is a subclass of int
};

// What a host sees of a value (State::kind).
enum class Kind { None, Bool, Int, Float, Str, List, Tuple, Dict, Set, Function, Method, Generator, Type, Instance, Host, Other };

// The arguments of a native call: positional ones, then keyword ones (names are str values).
struct CallArgs {
  const Value* pos = nullptr;
  int npos = 0;
  const Value* kwnames = nullptr;
  const Value* kwvals = nullptr;
  int nkw = 0;
  Value operator[](int k) const { return k < npos ? pos[k] : Value::null(); }
  // The keyword argument NAME, or null.
  Value kw(std::string_view name) const;
};

// What a native function returns: a value, an error (raised with State::error or State::raise), or a suspension of the
// running task. The internal kinds are the evaluator's (a tail call, a generator resume).
struct NRes {
  enum K : std::uint8_t { Ret, Err, Suspend, Internal } k;
  Value v;
  static NRes ret(Value x) { return NRes{Ret, x}; }
  static NRes err() { return NRes{Err, Value()}; }
  static NRes suspend() { return NRes{Suspend, Value()}; }
};

typedef NRes (*NativeFn)(State& S, const CallArgs& a, void* data);

// A host class: attribute and call hooks for objects the host makes with State::host_object. Hooks run inside the
// evaluator; they may allocate values and raise (State::error), and call() may suspend.
// It must outlive the State (finalize runs for every object left when the State goes).
struct HostClass {
  const char* name = "host";
  virtual ~HostClass() {}
  // Sets OUT and returns true, or returns false for an AttributeError (or after raising one of its own, NRes is not needed:
  // a raised error is kept).
  virtual bool getattr(State& S, Value self, std::string_view name, Value& out);
  virtual bool setattr(State& S, Value self, std::string_view name, Value v);
  virtual NRes call(State& S, Value self, const CallArgs& a);
  // Values the host data keeps alive: call S.mark(v) for each.
  virtual void trace(State& S, void* data);
  // The object is unreachable and freed.
  virtual void finalize(void* data);
  virtual std::string repr(State& S, Value self);
};

// The outcome of running Python.
struct Result {
  enum Status { Done, Suspended, Error } status = Done;
  Value value;            // Done: the value (an expression's, a call's; None for a block)
  Task* task = nullptr;   // Suspended: the token for resume / throw_into / abandon (a stale token is refused)
  std::string exc_type;   // Error: the exception class name
  std::string message;    // Error: str(exception)
  std::vector<std::string> traceback;  // Error: "File "NAME", line N, in FUNC", outermost first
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

struct StateImpl;

struct State {
  State();
  ~State();
  State(const State&) = delete;
  State& operator=(const State&) = delete;

  // ---- running ----
  // Runs a block of statements with the globals dict as its namespace.
  Result exec(std::string_view src, std::string_view filename = "<string>");
  // Evaluates one expression against the globals.
  Result eval(std::string_view src, std::string_view filename = "<string>");
  // Calls a callable.
  Result call(Value fn, const std::vector<Value>& args);
  // Tier -1: execution counts per instruction of a Func's code (empty when fn is not a Func). The vector
  // is sized to the code even when profile_counts was off, so hot and cold instructions compare directly.
  std::vector<std::uint64_t> instruction_counts(Value fn);
  // Compiles a block of statements to a bytecode image: the same bytes on every target, loadable by any State of this
  // version. Empty, with ERROR (when given) set to the SyntaxError, when SRC does not compile.
  std::vector<std::uint8_t> compile_to_bytes(std::string_view src, std::string_view filename = "<string>", Result* error = nullptr);
  // Runs an image like exec. One from another version, damaged (its checksum) or malformed is an Error (ValueError) and
  // nothing runs. The checks are for damage: an image is trusted as much as source, like a .pyc.
  Result exec_bytes(const std::uint8_t* data, std::size_t size);
  // The checks of exec_bytes without running: Done or that Error.
  Result check_bytes(const std::uint8_t* data, std::size_t size);
  // Continues a suspended task: the suspended native call returns V.
  Result resume(Task* t, Value v);
  // Continues a suspended task by raising an exception of the built-in class EXC_TYPE (or a class in globals) at the call.
  Result throw_into(Task* t, std::string_view exc_type, std::string_view message);
  // Drops a suspended task: an uncatchable abort unwinds it at the suspended call, running finally blocks and with exits
  // (which cannot suspend); then generators nothing reaches any more are closed.
  void abandon(Task* t);
  // A full collection; generators it finds unreachable are closed (their finally blocks run, without suspension).
  void collect();

  // ---- namespaces ----
  Value globals();  // the dict
  Value get_global(std::string_view name);  // null when unset
  void set_global(std::string_view name, Value v);
  void del_global(std::string_view name);
  // `import NAME` binds MODULE (a dict, a host object or any value with attributes).
  void register_module(std::string_view name, Value module);
  // A native function value; def_builtin binds it as a builtin (seen when no global hides it).
  Value native(std::string_view name, NativeFn fn, void* data = nullptr);
  void def_builtin(std::string_view name, Value v);
  Value builtin(std::string_view name);  // null when absent
  Value host_object(HostClass* cls, void* data);
  void* host_data(Value v);  // null when V is not a host object
  HostClass* host_class(Value v);

  // ---- values ----
  Value str(std::string_view s);
  Value list(const std::vector<Value>& items = {});
  Value tuple(const std::vector<Value>& items = {});
  Value dict();
  Value set(const std::vector<Value>& items = {});
  void list_append(Value list, Value v);
  // Raw dict access for hashable keys (no Python code runs). dict_set returns false for an unhashable key.
  bool dict_set(Value d, Value k, Value v);
  Value dict_get(Value d, Value k);  // null when absent
  bool dict_del(Value d, Value k);

  Kind kind(Value v);
  std::string_view str_view(Value v);  // a str's UTF-8 bytes; empty for others
  std::size_t len(Value v);           // list, tuple, dict, set, str (code points)
  Value item(Value seq, std::size_t i);   // list / tuple element
  // The entries of a dict in order, or a set's elements (value null).
  void items(Value container, const std::function<void(Value k, Value v)>& f);
  std::string type_name(Value v);
  Value instance_dict(Value inst);  // an instance's attributes (a dict), null for others
  std::string repr(Value v);
  std::string to_str(Value v);
  bool truthy(Value v);
  bool equal(Value a, Value b);  // ==, for built-in values (instances by identity)

  // ---- errors, for natives ----
  // Raises a new instance of the built-in exception class TYPE ("ValueError", ...) and returns NRes::err().
  NRes error(std::string_view type, std::string_view msg);
  // Raises EXC (an exception instance or class).
  NRes raise(Value exc);

  // ---- GC ----
  void mark(Value v);  // for HostClass::trace
  int pin(Value v);
  void unpin(int slot);
  Value pinned(int slot);
  void set_pinned(int slot, Value v);

  // ---- host sinks and limits ----
  std::function<void(std::string_view)> out;   // print(); default stdout
  std::function<void(std::string_view)> err;   // warnings ("Exception ignored in ..."); default stderr
  int max_depth = 1000;                        // Python frames per task (RecursionError)
  // Feedback before speculation (docs/notes/ast.md, "Feedback"): a BINARY_OP/COMPARE_OP records operand classes
  // until feedback_warm agreeing observations, then specializes; a numeric deopt re-profiles at most
  // reprofile_max times. feedback_warm <= 1 specializes on the first operands and never re-profiles.
  int feedback_warm = 2;
  int reprofile_max = 2;
  // Tier 0/1: a code object records feedback only until its tier_warm-th entry, then promotes to tier 1
  // (specialization allowed). tier_warm <= 1 promotes on the first entry (no tier split).
  int tier_warm = 2;
  bool gc_stress = false;                      // collect at every safe point
  // Tier -1: count executions per instruction (Code::counts), read back with instruction_counts().
  // Off by default: the dispatch loop checks the flag once per instruction.
  bool profile_counts = false;
  // Heap limit in bytes (0: none). The heap is estimated (objects and their payloads); past the limit after a collection,
  // the running Python gets a MemoryError, and so does an operation asking for more than is left (a repetition, a join...).
  std::size_t heap_limit = 0;

  struct Stats {
    std::uint64_t collections = 0, minor_collections = 0, frees = 0, finalized_gens = 0, quickened = 0, deopts = 0;
    std::uint64_t feedback_records = 0, speculations_installed = 0, feedback_generic = 0, reprofiles = 0;
    std::uint64_t tier_promotions = 0;
    std::uint64_t heap_bytes = 0, memory_errors = 0;  // heap_bytes: the estimate as of the last safe point
  } stats;

  StateImpl* I;
};

}  // namespace py
}  // namespace nfcast
