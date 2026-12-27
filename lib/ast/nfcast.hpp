// nfcast: a self-specializing AST interpreter for a Lua 5.4 subset (docs/notes/ast.md).
//
// The source is parsed into a tree of nodes that evaluate themselves. A node starts generic, watches the types that reach
// it and rewrites itself into a specialized node (integer addition, a table field with an inline cache, a call of a
// known kind); a guard that fails falls back to a generic node. Values are tagged (nil, boolean, 64-bit integer, double,
// string, table, function, host object); collectable objects live in one heap with a precise mark-and-sweep collector.
//
// This header is what a host needs: values, the heap objects it may create, State, and the error type. The node classes
// are private (nfcast_impl.hpp). Not thread safe: one State is used by one thread at a time.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// [[nfcxx::external]] where the compiler knows it (nfcxx's front end; others report 0 and get nothing): the member holds
// memory outside any checked frame only, here a heap object. nfcxx's borrow checker refuses to store a local's address
// there, so a pointer loaded from it is known to outlive the frames that load it (docs/notes/pathb-borrowck.md).
#if defined(__has_cpp_attribute)
#if __has_cpp_attribute(nfcxx::external)
#define NFCAST_EXTERNAL [[nfcxx::external]]
#endif
#endif
#ifndef NFCAST_EXTERNAL
#define NFCAST_EXTERNAL
#endif

namespace nfcast {

struct State;
struct GCObject;
struct String;
struct Table;
struct Closure;
struct Native;
struct HostObject;
struct Cell;
struct Proto;
struct Frame;
struct Node;

// T_DEAD is a table key whose value was removed and whose object may be gone (never dereferenced); T_CELL is the box of a
// captured local in a frame slot. Neither is ever visible to a script.
enum Tag : std::uint8_t {
  T_NIL = 0,
  T_FALSE = 1,
  T_TRUE = 2,
  T_INT = 3,
  T_FLT = 4,
  T_DEAD = 5,
  T_STR = 6,
  T_TAB = 7,
  T_FUN = 8,
  T_HOST = 9,
  T_CELL = 10
};

enum GCType : std::uint8_t { G_STRING, G_TABLE, G_CLOSURE, G_NATIVE, G_CELL, G_HOST };

struct GCObject {
  GCObject* gcnext;
  GCType gctype;
  std::uint8_t marked;
};

// A value: 16 bytes. Truthiness is `t >= T_TRUE`; the collectable kinds are `t >= T_STR`.
struct Value {
  Tag t;
  union {
    std::int64_t i;
    double d;
    NFCAST_EXTERNAL GCObject* o;
  };
  Value() : t(T_NIL), i(0) {}
  static Value boolean(bool b) {
    Value v;
    v.t = b ? T_TRUE : T_FALSE;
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
    v.t = T_FLT;
    v.d = x;
    return v;
  }
  static Value object(Tag t, GCObject* p) {
    Value v;
    v.t = t;
    v.o = p;
    return v;
  }
  static Value str(String* s) { return object(T_STR, reinterpret_cast<GCObject*>(s)); }
  static Value table(Table* x) { return object(T_TAB, reinterpret_cast<GCObject*>(x)); }
  static Value function(Closure* x) { return object(T_FUN, reinterpret_cast<GCObject*>(x)); }
  static Value function(Native* x) { return object(T_FUN, reinterpret_cast<GCObject*>(x)); }
  static Value host(HostObject* x);  // HostObject has a vtable: the GCObject base is not at offset 0, so it is converted, not cast

  bool is_nil() const { return t == T_NIL; }
  bool truthy() const { return t >= T_TRUE; }
  bool is_gc() const { return t >= T_STR; }
  bool is_number() const { return t == T_INT || t == T_FLT; }
  bool is_bool() const { return t == T_FALSE || t == T_TRUE; }
  String* s() const { return reinterpret_cast<String*>(o); }
  Table* tab() const { return reinterpret_cast<Table*>(o); }
  HostObject* hostobj() const;
  bool is_closure() const;
  bool is_native() const;
  Closure* closure() const { return reinterpret_cast<Closure*>(o); }
  Native* native() const { return reinterpret_cast<Native*>(o); }
};

// ---- strings ----------------------------------------------------------------------------------------------------
// Strings of up to 40 bytes are interned (equal contents, equal pointer); longer ones are compared by content.
struct String : GCObject {
  std::uint32_t hash;
  std::uint32_t len;
  String* hnext;  // the intern table's chain
  bool interned;
  const char* data() const { return reinterpret_cast<const char*>(this + 1); }
  char* mdata() { return reinterpret_cast<char*>(this + 1); }
  std::string_view view() const { return std::string_view(data(), len); }
};

// ---- tables -----------------------------------------------------------------------------------------------------
// An array part for the keys 1..asize and a hash part (open addressing, linear probing; a removed key stays as a dead key
// with a nil value until the next rehash, so that `next` keeps working while a loop clears fields).
struct TNode {
  Value key;
  Value val;
};

struct Table : GCObject {
  Value* arr;
  std::uint32_t asize, acap;
  TNode* nodes;
  std::uint32_t hcap;   // a power of two, or 0
  std::uint32_t hused;  // occupied nodes, dead keys included
  Table* meta;
  std::uint8_t absent;  // bit k set: metamethod k is known to be absent (reset whenever the table is written)

  Value get(const Value& k) const;
  Value get_int(std::int64_t k) const {
    if (static_cast<std::uint64_t>(k) - 1u < asize) return arr[k - 1];
    return get_int_hash(k);
  }
  Value get_int_hash(std::int64_t k) const;
  Value get_str(const String* k) const;
  // The index of the node whose key is the string K, or -1.
  long find_str(const String* k) const;
  // Raw writes. The key must not be nil or NaN (the caller checks); a float key with an integer value is normalized.
  void set(State& S, const Value& k, const Value& v);
  void set_int(State& S, std::int64_t k, const Value& v);
  void set_str(State& S, String* k, const Value& v);
  // A border (`#t` without metamethods).
  std::int64_t length() const;
  // Iteration: the entry after KEY (nil: the first). Returns false at the end. KEY not in the table throws an error.
  bool next(State& S, Value& key, Value& val) const;
  void reserve_array(State& S, std::uint32_t n);
  // Moves the keys asize+1, asize+2, ... that wait in the hash part into the array part.
  void absorb(State& S);
};

// ---- functions --------------------------------------------------------------------------------------------------
struct Cell : GCObject {  // a local variable that a closure captured
  Value v;
};

struct Closure : GCObject {
  Proto* proto;
  std::uint32_t nup;
  Cell** up;
};

// The arguments of a native function, and where its results go.
struct Args {
  Value* v;
  int n;
  Value operator[](int k) const { return k < n ? v[k] : Value(); }
};

struct Rets {
  Value* p;
  int n, cap;
  alignas(Value) unsigned char buf[3 * sizeof(Value)];
  Rets() : p(reinterpret_cast<Value*>(buf)), n(0), cap(3) {}
  ~Rets() {
    if (p != reinterpret_cast<Value*>(buf)) std::free(p);
  }
  Rets(const Rets&) = delete;
  Rets& operator=(const Rets&) = delete;
  void push(const Value& v) {
    if (n == cap) grow();
    p[n++] = v;
  }
  Value first() const { return n ? p[0] : Value(); }
  void grow();
};

typedef void (*NativeFn)(State& S, Args a, Rets& r, Native& self);

struct Native : GCObject {
  NativeFn fn;
  const char* name;
  void* data;  // for the host's use
  Value up;    // one upvalue (a bound receiver, say); marked by the collector
  // Null, or the signature under which code compiled by the tier may call the native (docs/notes/ast.md, "Native calls"): a letter
  // per argument, '>', and one for the result: 'i' an integer, 'f' a float, 'n' a number of either kind, 'b' a boolean, and for the
  // result also 'v', none ("ii>f", "n>v"). The native may have side effects. It promises to return exactly the one value its result
  // letter names (none for 'v'), and not to read or assign the globals and upvalues of the script that calls it other than through
  // its arguments; it may call script functions. A string that lives as long as the native (a literal, or State::keep_name).
  const char* tier_sig;
};

// A host object: a value the script can index, assign to, call methods on and compare, whose behavior the host
// implements. Allocate with State::new_host; the collector deletes it when it is unreachable (release() first).
struct HostMember {
  virtual ~HostMember() {}
  bool is_method = false;
  virtual Value get(State& S, HostObject* self) = 0;               // a property read; for a method, the bound function
  virtual void set(State& S, HostObject* self, const Value& v) = 0;  // a property write (throws if read-only)
  virtual void call(State& S, HostObject* self, Args a, Rets& r) = 0;  // obj:method(args); A excludes the receiver
};

struct HostObject : GCObject {
  virtual ~HostObject() {}
  // Objects of one class return the same key: the inline caches of the nodes are keyed by it.
  virtual const void* type_key() const = 0;
  // The member NAME of this object's class, or null. The member must outlive the State (nodes cache it).
  virtual HostMember* member(State& S, String* name) = 0;
  virtual std::string describe() const { return "userdata"; }
  virtual bool same_as(const HostObject* other) const { return this == other; }  // for ==
  std::size_t gc_extra = 0;  // the bytes it keeps besides itself (State::host_bytes), counted in the heap until it is collected
};

// ---- errors -----------------------------------------------------------------------------------------------------
// A script error in flight: the C++ exception that unwinds the evaluator (and runs the destructors of the host frames
// it crosses). V is the error value; TRACE the call stack where it was raised, filled in when no pcall is active.
struct Thrown {
  Value v;
  std::vector<std::string> trace;
};

struct Stats {
  std::uint64_t rewrites = 0;       // nodes that replaced themselves with a specialized or a generic node
  std::uint64_t deopts = 0;         // of those, rewrites away from a specialized node after a guard failed
  std::uint64_t generic_ops = 0;    // operations that took a slow path (arithmetic, comparison, index, call, concat)
  std::uint64_t gc_cycles = 0;
  std::uint64_t gc_oom = 0;  // "not enough memory" errors raised under State::memory_limit
  std::uint64_t inlined_sites = 0;   // call sites that were rewritten into an inlined call (docs/notes/ast.md, "Inlining")
  std::uint64_t inlined_calls = 0;   // calls run as inlined bodies
  std::uint64_t inline_declined = 0; // call sites that were looked at and left as calls (callee too big, recursive, ...)
  std::uint64_t inline_substituted = 0;  // arguments of inlined sites that the clone reads where they are instead of from a slot
  // Type feedback (docs/notes/ast.md, "Feedback"): arithmetic, comparison, index and field nodes record the types of their operands
  // (keys, receivers) before they specialize.
  std::uint64_t feedback_records = 0;        // observations recorded by nodes that had not specialized yet
  std::uint64_t speculations_installed = 0;  // specialized nodes installed from the types of recorded operands (also after a re-profile;
                                             // index and field nodes too: an integer or string key, a table or host receiver)
  std::uint64_t feedback_generic = 0;        // nodes that gave up speculating (operands of two kinds, or not numbers) and stayed generic;
                                             // also a node past State::reprofile_max re-profiles, after a deopt
  std::uint64_t reprofiles = 0;              // deopts on numbers (or on the other key kind of an index, the other receiver kind of a
                                             // field) that sent a specialized node back to recording (at most State::reprofile_max per
                                             // node; docs/notes/ast.md, "Feedback")
  std::uint64_t generic_reads = 0;           // reads of t[k] and t.name made by the generic nodes (IndexGen, FieldGen): the table lookups
                                             // the feedback did not specialize. Index and field profile nodes read as the specialized
                                             // nodes do and count nothing here (docs/notes/ast.md, "Feedback")
  // The tier (docs/notes/ast.md, "Tiering"); all zero while it is off.
  std::uint64_t tier_compiled = 0;    // versions of functions that became callable native code (compiled here or loaded from the cache)
  std::uint64_t tier_compiles = 0;    // runs of the nfcxx driver
  std::uint64_t tier_cache_hits = 0;  // versions loaded from the cache without running the driver
  std::uint64_t tier_share_hits = 0;  // versions that took the shared object of an earlier one with the same Merkle hash (TierOptions::share)
  std::uint64_t tier_share_conflicts = 0;  // share == 2: a hash hit whose generated code is not the code of the entry (must stay 0)
  std::uint64_t tier_jit = 0;           // versions whose code pathb-jit made or loaded in this process (TierOptions::route Jit)
  std::uint64_t tier_jit_fallbacks = 0; // versions that route gave to the shared-object route (pathb-jit not built, a refused unit)
  std::uint64_t tier_jit_upgrades = 0;  // versions that went from pathb-jit's code to their shared object (TierOptions::upgrade)
  std::uint64_t tier_il = 0;            // versions whose IL the tier wrote itself: no child process (TierOptions::route Il)
  std::uint64_t tier_il_fallbacks = 0;  // versions that route gave to the Jit route (a unit its writer does not take, IL pathb-jit refused)
  std::uint64_t tier_ineligible = 0;  // functions that are not numeric kernels (counted once per function)
  std::uint64_t tier_failed = 0;      // versions whose compile failed (no driver, a compiler error, a timeout, a dlopen error)
  std::uint64_t tier_calls = 0;       // calls that ran as native code
  std::uint64_t tier_bailouts = 0;    // calls of a compiled function that ran in the interpreter instead: an argument or a binding
                                      // the code did not assume (tier_guard_misses), or a run abandoned half way (tier_aborts)
  std::uint64_t tier_guard_misses = 0;
  std::uint64_t tier_aborts = 0;      // runs abandoned after starting: an integer // or % by zero, a for step of zero, a recursion too deep
  std::uint64_t tier_native_calls = 0;  // calls of natives (Native::tier_sig) that compiled code made
  std::uint64_t tier_replays = 0;       // calls of such natives that were answered from the record of an abandoned run, not run again
  // On-stack replacement of loops (a `for`, `while` or `repeat` loop taken over by compiled code in the middle of a call).
  std::uint64_t tier_osr_runs = 0;        // loops (or the rest of a loop) that native code ran to the end
  std::uint64_t tier_osr_bailouts = 0;    // times a loop that has compiled code went on in the interpreter: a local or a binding the code
                                          // did not assume, or a run abandoned half way (the interpreter then goes on from the same point)
  std::uint64_t tier_osr_ineligible = 0;  // loops that cannot be compiled (counted once per loop)
  // Table stores of compiled code (docs/notes/ast.md, "Table stores in the C tier").
  std::uint64_t tier_store_calls = 0;     // stores compiled code made through Table::set_int (an append, a key of the hash part) and not in place
  std::uint64_t tier_store_undone = 0;    // stores of abandoned runs that were undone (the interpreter makes them again)
  std::uint64_t tier_osr_resumes = 0;     // abandoned runs of a loop that went on in the interpreter from a checkpoint, not from the takeover
  // The machine-code tier for loops (nfcast_jit.hpp, docs/notes/ast.md, "JIT"); all zero unless TierOptions::jit is set.
  std::uint64_t jit_compiled = 0;      // loops encoded to machine code
  std::uint64_t jit_entries = 0;       // takeovers: machine code ran the loop to its end
  std::uint64_t jit_guard_misses = 0;  // takeovers refused by the entry guard (a live-in local was not an integer): the interpreter went on
  std::uint64_t jit_bailouts = 0;      // times compiled code handed a loop back to the interpreter: the guard misses, and the deopts (a
                                       // zero divisor, which raises the error)
  std::uint64_t jit_refused = 0;       // loops the JIT refused at compile time (counted once per loop)
  std::uint64_t jit_tierups = 0;       // times machine code left a loop because its iterations reached TierOptions::jit_tierup
  std::uint64_t jit_call_mismatches = 0;  // calls in compiled code whose result was not the kind the code expected: the statement that
                                          // made the call was finished by the interpreter, and the loop went on in the interpreter from there
  std::uint64_t jit_grows = 0;         // table stores outside the array part that compiled code made through Table::set_int (an append,
                                       // a store that grows the table or goes to the hash part) instead of leaving for them
  std::uint64_t jit_versions = 0;      // versions of a loop's code made after its first, for other kinds of locals or elements (each
                                       // also counts in jit_compiled)
  std::uint64_t jit_safepoints = 0;    // times compiled code left at a loop edge for a safe point of the collector, and went on
  // Compute count (docs/notes/ast.md, "Stats"; docs/notes/profiler.md, "Next steps", item 3): one per evaluation of a node by the
  // interpreter, counted where the node's eval, evalMulti or exec runs. Nodes run by compiled code (the tier, the JIT) count nothing.
  // Counted only in a build with NFCAST_COUNT_NODES defined; otherwise it stays 0.
  std::uint64_t node_evals = 0;
};

// Tiering is off unless a State is given options (or NFCAST_TIER is set in the environment, for the test drivers). A function
// that is called (or loops) often enough and is a numeric kernel (docs/notes/ast.md) is lowered to C++, compiled by the nfcxx
// driver into a shared object (cached on disk by a hash of the source) and called in place of the tree.
struct TierOptions {
  enum Mode { Off, Sync, Async };
  Mode mode = Sync;                 // Sync: the call that makes a function hot waits for the compile; Async: the compile runs in a child
                                    // process while the interpreter goes on, and its result is picked up by a later call
  unsigned threshold = 2000;        // calls (that no compiled code served) before a function is compiled
  unsigned loop_threshold = 50000;  // loop iterations in a function before it is compiled
  unsigned jobs = 2;                // Async: how many compiles run at once; the others wait
  std::string driver;               // the nfcxx driver; default: $NFCXX, <repo>/nfcxx found from this source file, `nfcxx` on PATH
  std::string cache_dir;            // default: $NFCAST_TIER_CACHE, else $TMPDIR (or /tmp)/nfcast-tier-cache-<uid>
  std::string rt_dir;               // the directory with nfcast_tier_rt.h; default: lib/ast next to the driver, or next to this source file
  unsigned timeout = 120;           // seconds one compile may take
  bool osr = true;                  // a hot loop is compiled and taken over in the middle of the call (NFCAST_TIER_OSR=0 turns it off)
  bool jit = false;                 // a hot integer loop is compiled to x86-64 machine code (nfcast_jit.hpp; the driver takes --jit, with the tier on)
  unsigned jit_tierup = 1000000;    // with jit and osr: iterations a loop runs in machine code before the C tier is asked to compile it; once
                                    // that code is ready it takes the loop over at the next iteration the interpreter runs, and the machine code
                                    // runs it until then (0: never; NFCAST_JIT_TIERUP=n; docs/notes/ast.md, "JIT tier-up")
  unsigned share = 0;               // 1: versions with the same Merkle hash of their lowered form share one shared object (NFCAST_TIER_SHARE=1;
                                    // docs/notes/astro.md, "lib/ast spike"); 2: the same, but every version is still generated and compared
  // How the generated C++ becomes code (docs/notes/ast.md, "Compiling"). SharedObject: `nfcxx -shared` and dlopen. Jit (opt-in;
  // NFCAST_TIER_JIT=pathb in the environment makes it the default): Path B's front half writes the unit's QBE IL in the child
  // process and pathb-jit (tools/pathb-jit) compiles it in this process: no QBE, assembler, linker, shared object or dlopen. A unit
  // the route cannot take (pathb-jit not built, a profile build, IL that Path B or pathb-jit refuses) goes the SharedObject way.
  // Il (opt-in; NFCAST_TIER_JIT=il): the tier writes the unit's IL itself, from the typed lowered form, and pathb-jit compiles it in
  // this process: no C++, no front end, no child process at all ("The IL written by the tier"). A unit that route does not take
  // goes the Jit way, and from there the SharedObject way.
  enum Route { SharedObject, Jit, Il };
  static Route default_route();     // Jit when the environment has NFCAST_TIER_JIT=pathb, Il when it has NFCAST_TIER_JIT=il, else SharedObject
  Route route = default_route();
  bool direct = true;               // Jit: the child is Path B's compiler (scripts/pathb-cc.rb next to the driver), not the whole
                                    // driver, when it is there (NFCAST_TIER_DIRECT=0: always the driver)
  std::string jit_lib;           // Jit: the library to dlopen; default: $NFCAST_TIER_JIT_LIB, $NFCEVAL_JIT_LIB,
                                    // build/pathb-jit/libpathb-jit.so next to the driver or in this source's checkout, "libpathb-jit.so"
  bool upgrade = false;             // Jit: while pathb-jit's code runs, the unit's shared object is built in the background (in both
                                    // modes) and takes the calls once it is loaded; a later run loads it from the cache
                                    // (NFCAST_TIER_UPGRADE=1; not with share)
  unsigned il_max = ~0u;            // Il: only the first IL_MAX units are written as IL, the others go the Jit way (NFCAST_TIER_IL_MAX=n:
                                    // to find the unit whose IL is wrong by halving, and for the tests of the way back)
  unsigned store_log = 1u << 18;    // the most stores a compiled run may have in its undo log (32 bytes each; NFCAST_TIER_STORE_LOG=n).
                                    // A function that needs more is left to the interpreter, whose loops are taken over
  unsigned store_ckpt = 512;        // a loop that was taken over makes a checkpoint, and empties the log, at the top of an iteration
                                    // once it holds this many stores (NFCAST_TIER_STORE_CKPT=n)
  bool profile = false;             // the generated C calls __nfcxx_prof_enter / __nfcxx_prof_exit around every function (the profiler
                                    // runtime, lib/prof, is linked into each shared object; the compiles use the gcc back end). The
                                    // compile cache key and the Merkle hash include it, so plain and instrumented code never replace
                                    // each other (NFCAST_TIER_PROFILE=1; docs/notes/profiler.md, "Next steps", item 4)
};

struct TierState;

// ---- the interpreter ----------------------------------------------------------------------------------------------
struct State {
  State();
  ~State();
  State(const State&) = delete;
  State& operator=(const State&) = delete;

  // Compiles CODE as a chunk (a vararg function); null with *ERR set ("chunk:line: message near ...") on a syntax error.
  Closure* load(std::string_view code, const std::string& chunkname, std::string* err);
  // Calls FN with N arguments, appending its results to OUT. Throws Thrown.
  void call(const Value& fn, const Value* args, int n, Rets& out);

  // ---- creating values ----
  String* str(std::string_view s);
  Value strv(std::string_view s) { return Value::str(str(s)); }
  Table* new_table(std::uint32_t narr = 0, std::uint32_t nhash = 0);
  Native* new_native(NativeFn fn, const char* name, void* data = nullptr, const Value& up = Value());
  template <class T, class... A>
  T* new_host(A&&... a) {
    T* h = new T(static_cast<A&&>(a)...);
    link_host(h);
    return h;
  }
  void link_host(HostObject* h);

  // ---- globals and the standard library ----
  Table* globals = nullptr;
  Table* string_meta = nullptr;  // the metatable of every string; its __index is the string library
  void open_libs();               // base, string, table, math

  // ---- values that must survive collections: pins, and the stack ----
  int pin(const Value& v);
  void unpin(int id);
  Value pinned(int id) const { return pins[static_cast<std::size_t>(id)]; }

  // ---- collection ----
  void collect();
  std::size_t gc_bytes() const { return bytes; }
  std::size_t gc_threshold = 1 << 20;
  bool gc_stress = false;  // collect at every safe point (a function entry, a loop iteration), for tests; NFCAST_GC_STRESS=1
  // The next collection starts when the heap has grown to gc_pause percent of what the last one left (at least 1 MB, and never
  // past memory_limit). `collectgarbage("setpause", n)` sets it, as in Lua.
  int gc_pause = 200;
  // A ceiling on the heap, in bytes, 0 for none (NFCAST_MEMORY_LIMIT, with an optional K, M or G). A safe point that finds the
  // heap above it collects, and raises "not enough memory" (catchable by pcall, no position) when the heap is still above it; one
  // allocation that would take the heap past one and a half times the limit raises it at once, before the memory is taken.
  // LuaJIT 3.0's planned "public API to set allocator limits" (docs/notes/luajit.md, "Garbage collection").
  std::size_t memory_limit = 0;
  // Memory that the collector does not allocate but that the scripts keep alive (LuaJIT 3.0's "auxiliary memory in GC pacing"):
  // DELTA bytes more (or fewer) count towards the heap, so that the collection runs as often as that memory needs. A host object
  // that owns a buffer reports it with host_bytes, and gets it subtracted when it is collected.
  void adjust_bytes(std::ptrdiff_t delta);
  void host_bytes(HostObject* h, std::size_t n);  // H keeps N bytes besides itself (replaces what it reported before)
  [[noreturn]] void out_of_memory();

  // ---- syntax ----
  // The syntax extensions of LuaJIT 3.0 (docs/notes/luajit.md): `?:`, `?.`, `??`, `!` `&&` `||` `!=`, `~>>`, compound assignment,
  // `continue`, `const`, short functions, `...name`, `1_000`, `# line "file"`. A program that is valid Lua 5.4 means the same with
  // them; false reads Lua 5.4's syntax only. Read by `load`; NFCAST_EXT=0 switches them off.
  bool ext_syntax = true;
  // Lua 5.1 programs (docs/notes/ast.md, "Lua 5.1"): a numeral is a float and numbers print without ".0", an integer argument is
  // truncated, `goto` is a name, an unknown escape stands for its character, a vararg function has `arg`, and the libraries have
  // 5.1's functions. Set it before open_libs; NFCAST_LUA51=1 switches it on.
  bool lua51 = false;
  // Early binding of library fields (LuaJIT 3.0's planned "repurposed global+ scope", docs/notes/luajit.md): `math.abs`, where `math`
  // is a global that holds a table when the chunk is loaded and the chunk never assigns to `math` or its fields, is replaced by the
  // value `math.abs` has then (a later change of `math` does not reach it), and a field that is nil then is a load error, which catches
  // misspellings. Off by default; NFCAST_BIND=1 turns it on.
  bool bind_globals = false;
  // The ffi library (LuaJIT's ffi.cdef, ffi.C, ffi.load and ffi.string, without cdata; docs/notes/luajit.md, "ffi"): C functions
  // declared at run time and called directly. Off by default, because it lets a script call any C function and read any address:
  // NFCAST_FFI=1, or set it before open_libs().
  bool allow_ffi = false;
  std::shared_ptr<void> ffi_state;  // the ffi library's declarations and libraries

  // ---- inlining ----
  // A call site that has called the same script function INLINE_WARM times is rewritten into a node that runs a private copy of
  // the callee's body when the callee is small (docs/notes/ast.md). Set before running scripts; NFCAST_INLINE=0 switches it off,
  // NFCAST_INLINE_WARM=n sets the count.
  bool inlining = true;
  unsigned inline_warm = 2;

  // ---- type feedback ----
  // An arithmetic, comparison, index or field node records the types of its operands (keys, receivers) and installs its specialized
  // node once FEEDBACK_WARM observations agree (docs/notes/ast.md, "Feedback"); operands of two kinds make it stay generic. 1 (or 0)
  // specializes at the first operands, as the engine did before feedback. Set in code before running scripts (no environment variable).
  unsigned feedback_warm = 2;
  // A specialized arithmetic or comparison node whose guard fails on numbers (an index or field node on the other key or receiver
  // kind) goes back to recording its operands (a re-profile),
  // and specializes to their new type after FEEDBACK_WARM agreeing observations. A node re-profiles at most this many times in its
  // life; after that a further deopt leaves it generic for good (counted by feedback_generic). Set in code, not by environment.
  unsigned reprofile_max = 2;

  // ---- errors ----
  [[noreturn]] void error(const Value& v);                // raise V as is
  [[noreturn]] void rt_error(const std::string& msg);       // "chunk:line: msg" of the running script frame
  [[noreturn]] void arg_error(int argn, const char* fname, const std::string& msg);  // "bad argument #n to 'f' (msg)"
  std::vector<std::string> traceback() const;
  const char* keep_name(const std::string& s);  // a string that lives as long as the State (native function names)

  // ---- operations as the script does them (metamethods included) ----
  Value index(const Value& obj, const Value& key);
  void setindex(const Value& obj, const Value& key, const Value& val);

  // ---- conversions ----
  std::string tostring(const Value& v);  // honors __tostring
  static const char* type_name(const Value& v);
  Table* metatable_of(const Value& v) const;
  Value metamethod(const Value& v, const char* event);  // nil when none

  // ---- counts (docs/notes/ast.md, "Counts per line") ----
  // For a native function or a host object of the embedding program: it read READ and wrote WRITTEN bytes of what the script
  // reaches, charged to the script line that called it. Nothing in a build without NFCAST_COUNT_NODES, or with no script running.
  void report_bytes(std::uint64_t read, std::uint64_t written);

  Stats stats;
  void* userdata = nullptr;  // for the host's use (the nfcpoly backend keeps its Lang here)

  // ---- tiering (nfcast_tier.cpp) ----
  void enable_tier(const TierOptions& opt);  // TierOptions::Off turns it off again; versions already compiled stay usable
  TierOptions tier_options() const;          // the options the tier was last enabled with (mode Off when there is none)
  std::string tier_state(const Value& fn);   // what the tier made of a script function: "cold", "compiled ...", "ineligible: why", ...
  // The Merkle hashes of the lowered form of a script function called with arguments ARGS (their types are the signature): [0] is
  // the whole function, then every expression and statement in pre-order. Empty when it is not a kernel for these arguments.
  std::vector<std::uint64_t> tier_merkle(const Value& fn, const Value* args, int n);
  void tier_wait();                          // Async: waits for the compiles that are running and installs the results
  std::string tier_loops(const Value& fn);   // what the tier made of the loops of a script function ("line 3: compiled ii; line 9: ineligible: why")
  TierState* tier = nullptr;                 // null: tiering is off

  // ---- internal ----
  struct Impl;
  Impl* impl;
  std::size_t bytes = 0;
  Value* stack = nullptr;
  Value* stack_end = nullptr;
  Value* top = nullptr;
  Frame* cur = nullptr;
  int depth = 0;
  int max_depth = 1500;  // nested script calls; the evaluator recurses on the C++ stack (about 1 KB per level)
  int pcall_depth = 0;
  // The native function being run and how it was called: from a node (CALL_WHERE names the callee there, for "bad argument #1
  // to 'rep'") or from another native (NFN: errors get no position and use the qualified name, as Lua does).
  Node* call_where = nullptr;
  Native* cur_native = nullptr;
  bool nfn = false;
  std::vector<Value> pins;
  std::vector<int> free_pins;
  std::vector<Value> extra_roots;  // temporaries held by native code across a call into the script
  Value pending;                    // the error value in flight
  Native* next_fn = nullptr;        // the `next` function (for-in recognizes it)
  Native* ipairs_iter = nullptr;
  GCObject* all = nullptr;
};

inline Value Value::host(HostObject* x) { return object(T_HOST, static_cast<GCObject*>(x)); }
inline HostObject* Value::hostobj() const { return static_cast<HostObject*>(o); }
inline bool Value::is_closure() const { return t == T_FUN && o->gctype == G_CLOSURE; }
inline bool Value::is_native() const { return t == T_FUN && o->gctype == G_NATIVE; }

// ---- bytecode stack access (nfcast_bytecode.cpp; docs/notes/ast.md, "Bytecode stack access") ----
// The registers of the running frame when it is a function of a Lua 5.4 binary chunk: the innermost script function, which is the
// one that called the native. Registers are numbered from 0 as luac -l numbers them (R0 is the first parameter or local).
//   bc_stack_get(i)     the value of register i
//   bc_stack_set(i, v)  stores v in register i (through the Cell of a captured register)
//   bc_stack_top()      the number of registers of the frame (its maxstacksize): valid indices are 0 .. bc_stack_top() - 1
// Each one raises an error when the calling function is not a bytecode function, or when the index is not an integer in range.
void bc_stack_get(State& S, Args a, Rets& r, Native& self);
void bc_stack_set(State& S, Args a, Rets& r, Native& self);
void bc_stack_top(State& S, Args a, Rets& r, Native& self);
// Binds the three as the globals stack_get, stack_set and stack_top (a host may also register bc_stack_* under other names).
void bc_bind_stack_access(State& S);

// Number formatting and parsing exactly as Lua does it ("%.14g", integral floats print with ".0"; as Lua 5.1 does without).
std::string number_to_string(const Value& v, bool lua51 = false);
// A string as a number (decimal, hex, exponent, surrounding spaces); false when it is not one.
bool string_to_number(std::string_view s, Value* out);
// A float with an exact integer value as that integer.
bool float_to_integer(double d, std::int64_t* out);

}  // namespace nfcast
