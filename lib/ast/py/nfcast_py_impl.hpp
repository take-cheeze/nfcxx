// nfcast-py internals shared by its files (docs/notes/nfcast-py.md): heap objects, code objects, frames, the opcodes.
#pragma once
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <unordered_map>
#include <vector>

#include "nfcast_py.hpp"

// Ubuntu's arm-none-eabi newlib tests a misspelt macro and leaves the 64-bit PRI macros out; int64_t is long long there.
#if !defined(PRId64) && defined(__NEWLIB__) && __SIZEOF_LONG__ == 4
#define PRId64 "lld"
#define PRIu64 "llu"
#define PRIo64 "llo"
#define PRIx64 "llx"
#define PRIX64 "llX"
#endif

namespace nfcast {
namespace py {

// Bigints (nfcast_py_big.cpp), behind the int64 overflow paths.
Value parse_big_digits(StateImpl* I, std::string_view digits, int base);
bool parse_big_str(StateImpl* I, std::string_view s, int base, Value& out);
Value make_big(StateImpl* I, bool neg, std::vector<std::uint32_t> limbs);  // normalizes; shrinks to int64 when it fits
bool is_big(Value v);
int big_binop(StateImpl* I, int op, Value a, Value b, Value& out);  // 0 handled, 1 error raised
int big_cmp(Value a, Value b);                                      // int/bool/big operands: -1, 0 or 1
std::uint64_t big_hash(Value v);
std::string big_repr(Value v);
double big_to_double(Value v);
bool big_as_i64(Value v, std::int64_t& out);

enum OKind : std::uint8_t {
  K_STR,
  K_LIST,
  K_TUPLE,
  K_DICT,
  K_SET,
  K_FUNC,
  K_NATIVE,
  K_BOUND,
  K_GEN,
  K_FRAME,
  K_CODE,
  K_CELL,
  K_TYPE,
  K_INST,
  K_RANGE,
  K_ITER,
  K_SLICE,
  K_HOST,
  K_TASK,
  K_VIEW,
  K_WRAP,
  K_SUPER,
  K_BIG  // arbitrary-precision int: sign + magnitude, little-endian base 2^32 (nfcast_py_big.cpp)
};

struct Obj {
  Obj* gcnext;
  OKind kind;
  std::uint8_t marked;
};

struct Type;
struct Dict;
struct Code;
struct Frame;
struct Gen;
struct FmtPart;
struct Func;

struct Str : Obj {
  std::string s;
  std::uint32_t hash;
  bool hashed, interned;
  std::int32_t ncp;  // code points, -1 until counted
  std::string_view view() const { return s; }
};

struct List : Obj {
  std::vector<Value> v;
};
struct Tuple : Obj {
  std::vector<Value> v;
};

struct Big : Obj {
  bool neg = false;
  std::vector<std::uint32_t> limbs;  // magnitude, little-endian; empty == zero
};

// An insertion-ordered hash table (also the set): ENTRIES in order, a removed entry's key is null; INDEX maps a probe
// position to an entry (-1 empty, -2 removed).
struct DEntry {
  Value k, v;
  std::uint32_t h;
};
struct Dict : Obj {
  std::vector<DEntry> e;
  std::vector<std::int32_t> idx;
  std::size_t used = 0;
  std::uint64_t version = 0;  // bumped by dict_set/dict_del/dict_clear: the inline caches' guard
};

struct Cell : Obj {
  Value v;
};

struct Func : Obj {
  Code* code;
  Dict* globals;
  std::vector<Value> defaults;
  Dict* kwdefaults;  // may be null
  std::vector<Cell*> closure;
  Str* name;
  Str* qualname;
  Dict* attrs;  // function attributes, may be null
};

struct Native : Obj {
  NativeFn fn;
  void* data;
  Str* name;
};

struct Bound : Obj {
  Value self, fn;
};

enum GenState : std::uint8_t { G_CREATED, G_SUSPENDED, G_RUNNING, G_DONE };
struct Gen : Obj {
  Frame* frame;
  Str* name;
  GenState st;
  bool listed;  // in StateImpl::fin_gens
};

struct ExcEntry {
  std::int32_t start, end, handler, depth;
};

enum CodeFlags : std::uint32_t { CO_VARARGS = 1, CO_VARKW = 2, CO_GENERATOR = 4, CO_NAMES = 8 /* module/class body */ };

struct Instr {
  std::uint8_t op;
  std::uint8_t aux;  // quickening state of the instruction
  std::uint16_t cache;
  std::int32_t arg;
  // Inline cache for the quickened LOAD_GLOBAL / LOAD_ATTR / CALL forms (not written to bytecode images: a loaded
  // image starts unquickened). cached: the global's value, the raw class attribute, or the callable; cache_key: the
  // Type* a LOAD_ATTR cache was taken on, or the names Tuple* a Q_CALL_KW cache was taken on; ver: the dict versions the cache was taken under (globals/builtins,
  // type dict/instance dict). Caches are not GC roots: StateImpl::collect clears them before marking.
  // For a Q_PROFILE instruction (feedback, docs/notes/ast.md) cache is the agreeing-observation count, ver[0] the
  // profiled class (0 int, 1 float, 2 str) and ver[1] the re-profile count.
  Value cached;
  void* cache_key = nullptr;
  std::uint64_t ver[2] = {};
  bool cache_ok = false;
  // Bound-method cache for the LOAD_ATTR forms: the Bound built by bind() for one exact self object, so a
  // hot attribute load on the same object does not allocate a fresh Bound per hit (as CPython caches them).
  // Guarded by the same versions as `cached` plus bound_self identity; cleared with the other caches.
  Value cached_bound;
  Obj* bound_self = nullptr;
};

struct Code : Obj {
  std::vector<Instr> code;
  std::vector<std::int32_t> lines;
  std::vector<Value> consts;
  std::vector<Str*> names;     // globals, attributes
  std::vector<Str*> varnames;  // locals: parameters first
  std::vector<Str*> cellvars, freevars;
  std::vector<std::int32_t> cell2arg;  // per cellvar: the parameter it starts from, or -1
  std::vector<ExcEntry> excs;  // innermost first
  int argcount = 0, kwonlycount = 0;
  std::uint32_t flags = 0;
  int stacksize = 0;
  // Tier 0/1: entries counts frame entries; tier 0 records feedback only, tier 1 may install caches.
  int entries = 0, tier = 0;
  // Tier -1: per-instruction execution counts, empty unless State::profile_counts is on (then sized on
  // first counted execution). Plain counters, not roots: the collector neither marks nor clears them.
  std::vector<std::uint64_t> counts;
  Str* name = nullptr;
  Str* qualname = nullptr;
  Str* filename = nullptr;
  int firstline = 0;
};

enum RetKind : std::uint8_t {
  R_NORMAL,     // push the result on the caller's stack
  R_DISCARD,    // drop it (a finalizer close, a task bottom)
  R_INIT,       // __init__: push the instance (ret_aux), which must have returned None
  R_GEN_NEXT,   // a generator resumed by next()/send(): a yield pushes its value, a return raises StopIteration
  R_GEN_DEF,    // next(gen, default): a return pushes ret_aux
  R_FOR,        // FOR_ITER: a yield pushes, a return ends the loop
  R_SEND,       // SEND (yield from): a yield pushes, a return replaces the receiver by the value and jumps
  R_CLOSE,      // close(): a yield raises RuntimeError, GeneratorExit / StopIteration out of it push None
  R_FINALIZE,   // a close by the collector: like R_CLOSE, but errors are reported and dropped
  R_FOR_DUNDER  // __next__ of an instance in FOR_ITER: StopIteration ends the loop
};

enum SendMode : std::uint8_t { SM_SEND, SM_THROW, SM_CLOSE };

struct Frame : Obj {
  Code* code;
  Func* func;
  Dict* globals;
  Dict* locals;  // CO_NAMES bodies
  std::vector<Value> r;  // locals, then the value stack
  std::vector<Cell*> cells;
  int sp;  // index into r
  int pc;
  Frame* back;
  Gen* gen;
  RetKind ret;
  SendMode send_mode;
  Value ret_aux;
  Value handled;  // the exception an except/finally block of this frame handles (bare raise, __context__)
  Value send_exc;
  int depth;
  int line() const;
};

struct Type : Obj {
  Str* name;
  Type* base;
  Dict* dict;
  bool is_exc;
  bool builtin;
};

// A traceback entry keeps its frame alive, as CPython's traceback does (a generator a frame's locals hold is not closed
// while the exception lives).
struct TbEntry {
  Code* code;
  int line;
  Frame* frame;
};
struct Inst : Obj {
  Type* type;
  Dict* dict;
  // exceptions
  Value args;  // a tuple
  Value cause, context;
  bool suppress_context;
  std::vector<TbEntry> tb;
};

struct Range : Obj {
  std::int64_t start, stop, step;
  std::int64_t len() const;
};

enum IterKind : std::uint8_t { I_SEQ, I_STR, I_DICT_K, I_DICT_V, I_DICT_I, I_RANGE, I_ZIP, I_ENUM, I_REV };
struct Iter : Obj {
  IterKind ik;
  Value src;
  std::int64_t i, aux;  // position; aux: enumerate counter, range step...
  std::size_t snap;      // dict: size when made
  std::vector<Value> subs;
};

struct Slice : Obj {
  Value lo, hi, step;
};

struct Host : Obj {
  HostClass* cls;
  void* data;
};

enum TaskStatus : std::uint8_t { TS_READY, TS_RUNNING, TS_SUSPENDED, TS_DONE };
struct Task : Obj {
  Frame* top;
  TaskStatus st;
  bool nested;    // run from inside a native: may not suspend
  bool aborting;  // abandon(): suspension refused
  bool listed;
  Value result;
  RetKind susp_ret;  // how the suspended call's value is delivered
  Value susp_aux;
};

struct View : Obj {  // dict.keys() / values() / items()
  Dict* d;
  IterKind ik;
};

enum WrapKind : std::uint8_t { W_STATIC, W_CLASS, W_PROPERTY };
struct Wrap : Obj {
  WrapKind wk;
  Value fn, setter;
};

struct Super : Obj {
  Type* start;  // lookups begin at start->base
  Value self;
};

// ---- opcodes ---------------------------------------------------------------------------------------------------------
enum Op : std::uint8_t {
  NOP,
  POP_TOP,
  COPY,  // push a copy of the ARGth item (1 = top)
  SWAP,  // swap top with the ARGth item
  LOAD_CONST,
  LOAD_FAST,
  STORE_FAST,
  DELETE_FAST,
  LOAD_DEREF,
  STORE_DEREF,
  DELETE_DEREF,
  LOAD_CLOSURE,
  LOAD_GLOBAL,
  STORE_GLOBAL,
  DELETE_GLOBAL,
  LOAD_NAME,
  STORE_NAME,
  DELETE_NAME,
  LOAD_CLASSDEREF,  // class body: its namespace first, then the enclosing function's cell
  BINARY_OP,        // arg: BinOp
  INPLACE_OP,
  UNARY_NEG,
  UNARY_POS,
  UNARY_NOT,
  UNARY_INVERT,
  COMPARE_OP,  // arg: CmpOp
  JUMP,
  POP_JUMP_IF_FALSE,
  POP_JUMP_IF_TRUE,
  JUMP_IF_FALSE_OR_POP,
  JUMP_IF_TRUE_OR_POP,
  GET_ITER,
  FOR_ITER,  // arg: where to go when the iterator is exhausted (the iterator popped)
  BUILD_LIST,
  BUILD_TUPLE,
  BUILD_SET,
  BUILD_MAP,
  BUILD_SLICE,
  BUILD_STRING,
  LIST_APPEND,  // append top to the list ARG down
  SET_ADD,
  MAP_ADD,
  LIST_EXTEND,
  SET_UPDATE,
  DICT_UPDATE,
  DICT_MERGE,  // ** in a call: duplicate keys are an error
  LIST_TO_TUPLE,
  FORMAT_VALUE,  // arg: conversion (0, 's', 'r', 'a') | 0x100 when a spec is on the stack
  UNPACK_SEQUENCE,
  UNPACK_EX,  // arg: before | after << 8
  BINARY_SUBSCR,
  STORE_SUBSCR,
  DELETE_SUBSCR,
  LOAD_ATTR,
  STORE_ATTR,
  DELETE_ATTR,
  CALL,     // arg: positional count
  CALL_KW,  // arg: count; a tuple of names on top
  CALL_EX,  // arg: 1 when a kwargs dict is on top; an args tuple below
  MAKE_FUNCTION,  // arg: 1 defaults tuple, 2 kwdefaults dict, 4 closure tuple; then the code and the qualname
  MAKE_CLASS,     // name, bases tuple, the body's namespace -> class
  RETURN_VALUE,
  YIELD_VALUE,  // arg 1: inside yield from
  GET_YIELD_FROM_ITER,
  SEND,  // arg: exit target
  RAISE_VARARGS,
  RERAISE,
  PUSH_EXC_INFO,
  POP_EXCEPT,
  CHECK_EXC_MATCH,
  TYPE_OF,
  IMPORT_NAME,  // arg: name index; pushes the module
  IMPORT_STAR,
  LOAD_LOCALS,    // a class body's namespace
  EXIT_SUPPRESS,  // a with exit's result: true when it suppresses (never for an abort)
  NUM_OPS
};

enum BinOp : std::uint8_t { B_ADD, B_SUB, B_MUL, B_TRUEDIV, B_FLOORDIV, B_MOD, B_POW, B_LSHIFT, B_RSHIFT, B_AND, B_OR, B_XOR, B_MATMUL };
enum CmpOp : std::uint8_t { C_LT, C_LE, C_EQ, C_NE, C_GT, C_GE, C_IN, C_NOTIN, C_IS, C_ISNOT };

// Quickened forms (Instr::aux): the specialization plan's first step (BINARY_OP / COMPARE_OP), then the inline
// caches of faster-cpython's adaptive interpreter: a versioned LOAD_GLOBAL, a per-type LOAD_ATTR and an exact-arity
// CALL, and FOR_ITER inlined over a range or a list.
enum Quick : std::uint8_t { Q_NONE = 0, Q_INT, Q_FLOAT, Q_GENERIC, Q_GLOBAL, Q_ATTR, Q_CALL, Q_ITER_LIST, Q_ITER_RANGE,
                             Q_PROFILE, Q_CALL_BOUND, Q_SUBSCR_SEQ, Q_CALL_KW, Q_ATTR_GENERIC, Q_CALL_EX, Q_STR,
                             Q_STORE_INST, Q_REPEAT, Q_NATIVE, Q_BOUND_NATIVE };  // Q_REPEAT: sequence * int;
                             // Q_NATIVE: a cached Native/Host; Q_BOUND_NATIVE: a cached Native behind a K_BOUND

// ---- the state --------------------------------------------------------------------------------------------------------
struct NamedType {
  const char* name;
  Type** slot;
};

struct StateImpl {
  State* S;
  Obj* heap = nullptr;
  std::size_t nobj = 0, threshold = 4096;
  // Heap bytes, an estimate (obj_size): exact after a collection, plus the objects made since (counted at the next safe
  // point: those from `heap` down to `measured`) and what older containers grew by (charge).
  std::size_t bytes = 0, gc_bytes = kGcMinBytes;
  std::size_t live_bytes = 0;  // what the last collection kept
  Obj* measured = nullptr;
  // After a MemoryError: the bytes allowed until a collection finds the heap well under the limit (half the extra room
  // below it), so a handler can run.
  std::size_t mem_grace = 0, mem_room = 0;
  static const std::size_t kGcMinBytes = 256 * 1024;
  std::unordered_map<std::string_view, Str*> interned;
  std::vector<Value> pins;
  std::vector<int> free_pins;
  std::vector<Task*> tasks;
  std::vector<Gen*> fin_gens;     // suspended generators with a handler around their pause point
  std::deque<Gen*> close_queue;   // unreachable ones to close
  bool interrupt = false;         // the evaluator checks at its safe points
  bool gc_wanted = false;
  // Generational collection: the heap list is newest-first, so the objects allocated since the last major
  // collection are the prefix above young_limit (the head at that collection). A minor collection traces
  // the roots as usual but sweeps only that prefix and never finalizes generators; a major collection
  // sweeps everything and resets the watermark. young_count counts the prefix (survivors after a minor).
  std::unordered_map<Str*, std::vector<FmtPart>> fmt_cache;  // parsed %-format strings, keyed by identity
  Obj* young_limit = nullptr;
  std::size_t young_count = 0;
  bool minor_wanted = false;
  static const std::size_t kMinorYoung = 1024;
  // A value that may have been a generator's last reference was dropped in a frame of depth drop_depth: the collection
  // that finds it waits until control is back at that depth (a call's arguments are dropped before the callee runs).
  bool drop_wanted = false;
  int drop_depth = 0;
  int fin_active = 0;  // finalizer closes running: one at a time
  int nest = 0;                   // nested runs (a native calling Python): no collection inside
  int native_depth = 0;

  Value exc = Value::null();  // the exception being raised (an Inst), null when none

  // Requests of a native back to the evaluator (NRes::Internal).
  enum Req : std::uint8_t { RQ_NONE, RQ_TAILCALL, RQ_GEN } req = RQ_NONE;
  Value req_fn;
  std::vector<Value> req_args;
  std::vector<Value> req_kwn, req_kwv;
  Gen* req_gen = nullptr;
  Value req_val;  // sent value or exception
  SendMode req_mode = SM_SEND;
  RetKind req_ret = R_GEN_NEXT;
  Value req_aux;

  Dict* globals = nullptr;
  Dict* builtins = nullptr;
  Dict* modules = nullptr;
  Dict* prelude = nullptr;  // the helpers written in Python (nfcast_py_lib.cpp)

  Type *t_object, *t_type, *t_none, *t_bool, *t_int, *t_float, *t_str, *t_list, *t_tuple, *t_dict, *t_set, *t_function,
      *t_builtin, *t_method, *t_generator, *t_range, *t_iter, *t_slice, *t_code, *t_cell, *t_frame, *t_host, *t_view,
      *t_staticmethod, *t_classmethod, *t_property, *t_super, *t_module;
  Type *e_base, *e_exc, *e_type, *e_value, *e_key, *e_index, *e_lookup, *e_stop, *e_genexit, *e_zero, *e_arith, *e_overflow,
      *e_name, *e_unbound, *e_attr, *e_runtime, *e_recursion, *e_notimpl, *e_assert, *e_import, *e_syntax, *e_abort,
      *e_keyboard, *e_systemexit, *e_memory;
  std::vector<Type*> all_types;

  // Interned names the evaluator looks up.
  Str *s_init, *s_str, *s_repr, *s_call, *s_iter, *s_next, *s_len, *s_getitem, *s_setitem, *s_delitem, *s_contains, *s_eq,
      *s_ne, *s_lt, *s_le, *s_gt, *s_ge, *s_hash, *s_bool, *s_enter, *s_exit, *s_name, *s_class, *s_dict, *s_args,
      *s_module, *s_qualname, *s_doc, *s_annotations, *s_builtins, *s_empty, *s_lambda, *s_genexpr, *s_listcomp,
      *s_setcomp, *s_dictcomp, *s_module_name, *s_getattr, *s_value, *s_neg, *s_pos, *s_abs, *s_int, *s_float, *s_index;
  Str* s_binop[13];
  Str* s_rbinop[13];
  Str* s_ibinop[13];

  explicit StateImpl(State* s) : S(s) {}

  // allocation
  template <class T>
  T* alloc(OKind k) {
    T* o = new T();
    o->kind = k;
    o->marked = 0;
    o->gcnext = heap;
    heap = o;
    if (++nobj > threshold) gc_wanted = true;
    if (++young_count >= kMinorYoung) minor_wanted = true;
    interrupt = true;  // the safe point measures it
    return o;
  }
  void charge(std::size_t n) {
    bytes += n;
    if (bytes > gc_bytes) interrupt = gc_wanted = true;
  }
  // After a container of an existing object grew from OLD_CAP elements.
  template <class V>
  void charge_growth(const V& v, std::size_t old_cap) {
    if (v.capacity() > old_cap) charge((v.capacity() - old_cap) * sizeof(typename V::value_type));
  }
  void list_push(List* l, Value v) {
    std::size_t c = l->v.capacity();
    l->v.push_back(v);
    charge_growth(l->v, c);
  }
  std::size_t obj_size(Obj* o);
  void measure_young();
  std::size_t mem_ceiling() const { return S->heap_limit > mem_grace ? S->heap_limit : mem_grace; }
  // Before allocating N bytes on behalf of Python: false (a MemoryError raised) when they would pass the limit even after
  // collecting what was made since the last collection.
  bool reserve(std::uint64_t n);
  void out_of_memory();  // raises MemoryError
  Str* new_str(std::string_view s);
  Str* intern(std::string_view s);
  List* new_list();
  Tuple* new_tuple();
  Dict* new_dict(OKind k = K_DICT);
  Type* new_type(std::string_view name, Type* base, bool builtin);
  Inst* new_inst(Type* t);
  Native* new_native(std::string_view name, NativeFn fn, void* data);
  Value mk_tuple(std::initializer_list<Value> xs);

  // GC
  void collect(bool finalize, bool minor = false);
  void mark(Value v);
  void mark_obj(Obj* o);
  std::vector<Obj*> gray;
  void free_obj(Obj* o);

  // errors
  Value new_exc(Type* t, std::string_view msg);
  NRes raise(Type* t, std::string_view msg);
  NRes raise_fmt(Type* t, const char* fmt, ...);
  NRes raise_value(Value exc);  // an instance or a class
  Type* exc_type_named(std::string_view name);

  // types and values
  Type* type_of(Value v);
  bool is_subtype(Type* a, Type* b);
  bool isinstance(Value v, Type* t) { return is_subtype(type_of(v), t); }
  const char* tname(Value v);
  Value lookup_type(Type* t, Str* name);  // null when absent
  bool truthy(Value v, bool& ok);
  bool hash(Value v, std::uint32_t& h);  // false: unhashable (raised)
  bool eq(Value a, Value b, bool& ok);   // ==
  int cmp_lt(Value a, Value b);          // 1 / 0, -1 on error
  bool repr(Value v, std::string& out);
  bool str(Value v, std::string& out);
  bool contains(Value container, Value x, bool& ok);
  std::int64_t str_len(Str* s);

  // dicts
  long dict_find(Dict* d, Value k, std::uint32_t h, bool& ok);
  bool dict_get(Dict* d, Value k, Value& out, bool& ok);
  Value dict_get_str(Dict* d, Str* k);  // null when absent; K is interned or a str
  bool dict_set(Dict* d, Value k, Value v);  // false: unhashable (raised)
  void dict_set_str(Dict* d, Str* k, Value v);
  bool dict_del(Dict* d, Value k, bool& found);
  void dict_clear(Dict* d);
  void dict_rebuild(Dict* d, std::size_t cap);

  // calls from C into Python: a nested run that may not suspend
  bool call_nested(Value fn, const std::vector<Value>& args, Value& out);
  bool call_method_nested(Value self, Str* name, const std::vector<Value>& args, Value& out, bool& found);

  // the evaluator (nfcast_py_vm.cpp)
  Result run_task(Task* t);
  Result resume_task(Task* t, Value v, bool is_exc);
  Task* new_task(Frame* bottom, bool nested);
  Result finish(Task* t);
  Frame* call_frame(Value fn, const std::vector<Value>& args);
  Frame* code_frame(Code* c);  // a module or eval frame over the globals
  Frame* call_frame(Func* fn, const std::vector<Value>& args);  // a function frame with args bound, for lowered entry points
  Value lowered_result;  // result of a lowered entry point run without a caller frame
  Value builtin_gen_close(Gen* g, Value& out);
  void run_finalizers();
  Result run_code(Code* c);
  Code* tramp_call = nullptr;
  Code* tramp_fin = nullptr;
  Value notimpl;

  // the library (nfcast_py_lib.cpp)
  void init_types();
  void init_builtins();
  NRes tail_call(Value fn, std::vector<Value> args);
  NRes resume_gen(Gen* g, Value v, SendMode m, RetKind how, Value aux = Value());
  bool iter_native(Value it, Value& out, bool& done);  // false on error; DONE at the end
  bool is_native_iterable(Value v);
  Value get_iter_native(Value v);  // null when V needs Python to iterate
  bool to_vector(Value v, std::vector<Value>& out);  // native iterables only (callers check is_native_iterable)
  Value prelude_fn(const char* name);

  // attributes (nfcast_py_vm.cpp)
  bool getattr(Value o, Str* name, Value& out);  // false: raised
  bool setattr(Value o, Str* name, Value v);
  bool delattr(Value o, Str* name);
  bool getattr_opt(Value o, Str* name, Value& out, bool& found);
  Value bind(Value fn, Value self, Type* owner);

  // compile (nfcast_py_compile.cpp)
  Code* compile(std::string_view src, std::string_view filename, int mode, std::string& err, int& err_line);
};

// number and string helpers (nfcast_py_obj.cpp)
std::string float_repr(double d);
bool format_spec(StateImpl* I, Value v, std::string_view spec, std::string& out);
enum St { ST_OK, ST_ERR, ST_SUSPEND };

// Generated by tools/nfcast-py-lower for a set of hot code objects: dispatch on f->code->qualname;
// ST_ERR (exc unset) when no lowered form exists. nfcast_py_lowered_names lists the lowered qualnames.
St nfcast_py_lowered(StateImpl* I, Frame* f);
const char* const* nfcast_py_lowered_names();

// Codegen API for lowered (generated C++) code objects: generated functions operate on the frame's
// stack directly and call these for operations the lowering does not inline. Lowered code contains
// no calls, yields or exception regions, so it never suspends; a helper returning false has raised.
struct Lowered {
  static void push(Frame* f, Value v);
  static Value pop(Frame* f);
  static bool binop(StateImpl* I, Frame* f, int op, Value a, Value b, bool inplace = false);  // pushes the result
  static bool compare(StateImpl* I, Frame* f, int op, Value a, Value b);  // pushes a bool
  static bool unary(StateImpl* I, Frame* f, int op, Value a);             // NEG/POS/NOT/INVERT, pushes
  static bool truthy(StateImpl* I, Value v, bool& out);
  static bool get_iter(StateImpl* I, Frame* f, Value v);                  // pushes an iterator
  static bool range_iter(StateImpl* I, Frame* f, int n);                   // pops n int args (1..3), pushes a range iterator
  static bool for_iter(StateImpl* I, Frame* f, Value& out);               // top is the iterator: pushes the next item, or pops it and returns false when exhausted
  static bool build_list(StateImpl* I, Frame* f, int n);                  // pops n values, pushes a list
  static bool build_tuple(StateImpl* I, Frame* f, int n);                 // pops n values, pushes a tuple
  static St finish(StateImpl* I, Frame* f, Value v);                      // RETURN_VALUE: deliver to the caller, or record I->lowered_result when there is none
};

// One parsed piece of a %-format string (nfcast_py_obj.cpp): a literal run, or a conversion. Parsing is
// cached per Str* in StateImpl::fmt_cache; rendering is runtime-dependent (argument count, mapping).
struct FmtPart {
  bool literal = false;
  std::string text;  // literal run
  bool mapping = false;
  std::string key;
  std::string flags;
  int width = -1, prec = -1;
  bool star_width = false, star_prec = false;
  char conv = 0;
  int index = 0;  // position of the conversion character in the format string
};
bool percent_format(StateImpl* I, std::string_view fmt, Value args, std::string& out);
bool percent_format(StateImpl* I, Str* fmt_str, Value args, std::string& out);  // cached parse

bool str_to_int(std::string_view s, int base, std::int64_t& out);
bool str_to_float(std::string_view s, double& out);
std::uint32_t hash_bytes(std::string_view s);
std::int64_t utf8_len(std::string_view s);
// The byte offset of code point I in S (S's length for I past the end).
std::size_t utf8_offset(std::string_view s, std::int64_t i);
void utf8_put(std::string& out, std::uint32_t cp);
std::uint32_t utf8_get(std::string_view s, std::size_t& pos);

inline Str* as_str(Value v) { return static_cast<Str*>(v.o); }
inline bool is_kind(Value v, OKind k) { return v.t == T_OBJ && v.o->kind == k; }
inline Value vobj(Obj* o) { return Value::object(o); }

enum CompileMode { M_EXEC, M_EVAL };

}  // namespace py
}  // namespace nfcast
