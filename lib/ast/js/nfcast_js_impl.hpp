// nfcast-js internals (docs/notes/nfcast-js.md): heap objects, code, frames, opcodes, StateImpl.
#pragma once
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "nfcast_js.hpp"

namespace nfcast {
namespace js {

enum GcKind : std::uint8_t { G_STR, G_SYM, G_OBJ, G_CELL, G_CODE, G_ACC, G_BIGINT };

// CELLS: a freed block of up to kCellMax bytes is kept on a list for its size and given out again, which costs a few
// instructions where the C library's malloc and free cost over a hundred. Each block is one that `operator new` gave, so a
// list may hold blocks of any State. A collection first gives back what the lists still hold (cells_trim): what the
// program did not need since the last one. With AddressSanitizer nothing is kept, so that it sees every use after a free.
#if !defined(NFCAST_JS_THREAD_LOCAL)
#define NFCAST_JS_THREAD_LOCAL thread_local  // empty: for a target without threads
#endif
#if defined(__SANITIZE_ADDRESS__)
#define NFCAST_JS_NO_CELLS 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(memory_sanitizer)
#define NFCAST_JS_NO_CELLS 1
#endif
#endif
enum : std::size_t { kCellStep = 2 * sizeof(void*), kCellMax = 32 * kCellStep };
struct FreeCell {
  FreeCell* next;
};
extern NFCAST_JS_THREAD_LOCAL FreeCell* free_cells[kCellMax / kCellStep + 1];
void* cell_new(std::size_t n);  // from the C library
void cells_trim();
inline void* cell_alloc(std::size_t n) {
#if !defined(NFCAST_JS_NO_CELLS)
  if (n <= kCellMax) {
    FreeCell*& head = free_cells[(n + kCellStep - 1) / kCellStep];
    if (FreeCell* c = head) {
      head = c->next;
      return c;
    }
  }
#endif
  return cell_new(n);
}
inline void cell_free(void* p, std::size_t n) {
#if !defined(NFCAST_JS_NO_CELLS)
  if (n <= kCellMax) {
    FreeCell*& head = free_cells[(n + kCellStep - 1) / kCellStep];
    head = ::new (p) FreeCell{head};
    return;
  }
#endif
  ::operator delete(p);
}
template <class T>
struct CellAlloc {
  typedef T value_type;
  CellAlloc() {}
  template <class U>
  CellAlloc(const CellAlloc<U>&) {}
  T* allocate(std::size_t n) { return static_cast<T*>(cell_alloc(n * sizeof(T))); }
  void deallocate(T* p, std::size_t n) { cell_free(p, n * sizeof(T)); }
  template <class U>
  bool operator==(const CellAlloc<U>&) const { return true; }
  template <class U>
  bool operator!=(const CellAlloc<U>&) const { return false; }
};
typedef std::vector<Value, CellAlloc<Value>> Values;

struct GcObj {
  std::uint8_t gk = G_OBJ;
  std::uint8_t marked = 0;
  // Deleted as the type it was made as (StateImpl::free_obj): N is right.
  static void* operator new(std::size_t n) { return cell_alloc(n); }
  static void operator delete(void* p, std::size_t n) { cell_free(p, n); }
};

struct Str;

// A string's UTF-16 text, which ends in a NUL that is not counted. It lies after the Str in the same cell (new_str), or, when
// long, in a std::u16string of its own (HELD). The concatenation of two long strings is kept as its halves (ROPE) and joined
// the first time the text is read, so that appending in a loop does not copy the whole string each time.
struct StrText {
  mutable const char16_t* p = u"";
  mutable std::size_t n = 0;
  mutable Str *left = nullptr, *right = nullptr;
  mutable std::u16string* held = nullptr;
  StrText() {}
  StrText(const StrText&) = delete;
  StrText& operator=(const StrText&) = delete;
  ~StrText() { delete held; }
  void hold(std::u16string x) const {
    held = new std::u16string(std::move(x));
    p = held->data();
    n = held->size();
  }
  void join() const;  // nfcast_js_obj.cpp
  std::u16string_view get() const {
    if (left) join();
    return {p, n};
  }
  std::u16string str() const { return std::u16string(get()); }
  operator std::u16string_view() const { return get(); }
  std::size_t size() const { return n; }
  std::size_t length() const { return n; }
  bool empty() const { return n == 0; }
  char16_t operator[](std::size_t i) const { return get()[i]; }
  char16_t back() const { return get().back(); }
  char16_t front() const { return get().front(); }
  std::u16string_view::const_iterator begin() const { return get().begin(); }
  std::u16string_view::const_iterator end() const { return get().end(); }
  const char16_t* data() const { return get().data(); }
  const char16_t* c_str() const { return get().data(); }
  template <class... A>
  std::u16string_view substr(A&&... a) const {
    return get().substr(std::forward<A>(a)...);
  }
  template <class... A>
  int compare(A&&... a) const {
    return get().compare(std::forward<A>(a)...);
  }
  int compare(const StrText& o) const { return get().compare(o.get()); }
  template <class... A>
  std::size_t find(A&&... a) const {
    return get().find(std::forward<A>(a)...);
  }
  template <class... A>
  std::size_t rfind(A&&... a) const {
    return get().rfind(std::forward<A>(a)...);
  }
  template <class... A>
  std::size_t find_first_of(A&&... a) const {
    return get().find_first_of(std::forward<A>(a)...);
  }
  template <class... A>
  std::size_t find_first_not_of(A&&... a) const {
    return get().find_first_not_of(std::forward<A>(a)...);
  }
};
inline bool operator==(const StrText& a, const StrText& b) { return a.get() == b.get(); }
inline bool operator!=(const StrText& a, const StrText& b) { return a.get() != b.get(); }
inline bool operator<(const StrText& a, const StrText& b) { return a.get() < b.get(); }
template <class T>
bool operator==(const StrText& a, const T& b) {
  return a.get() == b;
}
template <class T>
bool operator!=(const StrText& a, const T& b) {
  return a.get() != b;
}
template <class T>
bool operator==(const T& a, const StrText& b) {
  return a == b.get();
}
template <class T>
bool operator!=(const T& a, const StrText& b) {
  return a != b.get();
}
inline std::u16string operator+(const StrText& a, const StrText& b) { return a.str().append(b.get()); }
template <class T>
std::u16string operator+(const StrText& a, const T& b) {
  return a.str() + b;
}
template <class T>
std::u16string operator+(const T& a, const StrText& b) {
  return a + b.str();
}

struct Str : GcObj {
  StrText s;
  std::uint32_t hash = 0;
  bool atom = false;  // interned: property keys are atoms, compared by pointer
  bool inl = false;   // the text is in this cell
  static std::size_t cell_size(std::size_t n) { return sizeof(Str) + (n + 1) * sizeof(char16_t); }
};

struct Symbol : GcObj {
  Str* desc = nullptr;
  bool priv = false;  // a class's private name (#x): never listed among an object's keys
};

struct Cell : GcObj {
  Value v;
};

// The getter and setter of an accessor property (each a function or undefined).
struct Accessor : GcObj {
  Value get, set;
};

inline Value mk(Tag t, GcObj* p) {
  Value v;
  v.t = t;
  v.p = p;
  return v;
}
inline Value sv(Str* s) { return mk(T_STR, s); }
inline Str* as_str(Value v) { return static_cast<Str*>(v.p); }

enum Class : std::uint8_t {
  C_OBJECT,
  C_ARRAY,
  C_ARGUMENTS,
  C_FUNCTION,
  C_ERROR,
  C_BOOLEAN,
  C_NUMBER,
  C_STRING,
  C_SYMBOL,
  C_DATE,
  C_MAP,
  C_SET,
  C_ITER,
  C_GENERATOR,
  C_REGEXP,
  C_ARRAYBUFFER,
  C_TYPEDARRAY,
  C_DATAVIEW,
  C_HOST,
  C_BIGINT,
  C_PROXY  // a proxy whose target is not callable (a callable one is C_FUNCTION)
};

// (P_DATA, not P_ALL: <linux/wait.h> defines that, and Android's headers include it)
enum : std::uint8_t { P_WRITABLE = 1, P_ENUM = 2, P_CONFIG = 4, P_ACCESSOR = 8, P_DATA = 7 };

struct Prop {
  GcObj* key;  // an atom or a Symbol
  std::uint8_t flags;
  Value v;  // the value, or (P_ACCESSOR) an Accessor
};

// An object's properties: a vector whose first block can be the room behind the object itself (StateImpl::new_object).
struct PropList {
  Prop* p = nullptr;
  std::uint32_t n = 0;
  std::uint32_t cap : 31;
  std::uint32_t inside : 1;  // p is that room, not a block of its own
  PropList() : cap(0), inside(0) {}
  PropList(const PropList&) = delete;
  PropList& operator=(const PropList&) = delete;
  ~PropList() { drop(); }
  void drop() {
    if (p && !inside) cell_free(p, cap * sizeof(Prop));
  }
  std::size_t size() const { return n; }
  bool empty() const { return n == 0; }
  Prop* data() { return p; }
  Prop* begin() { return p; }
  Prop* end() { return p + n; }
  const Prop* begin() const { return p; }
  const Prop* end() const { return p + n; }
  Prop& back() { return p[n - 1]; }
  Prop& operator[](std::size_t i) { return p[i]; }
  const Prop& operator[](std::size_t i) const { return p[i]; }
  void reserve(std::size_t want) {
    if (want > cap) grow(want);
  }
  void push_back(const Prop& x) {
    if (n == cap) {
      Prop keep = x;
      grow(cap ? cap * std::size_t{2} : 4);
      p[n++] = keep;
    } else {
      p[n++] = x;
    }
  }
  void push_front(const Prop& x) {
    push_back(x);
    for (std::uint32_t i = n - 1; i > 0; i--) std::swap(p[i], p[i - 1]);
  }
  void erase(Prop* at) {
    for (Prop* q = at + 1; q < end(); q++) q[-1] = *q;
    n--;
  }
  void grow(std::size_t want);  // nfcast_js_obj.cpp
};

// Where a key is in an object's `props`, once there are many: open addressing, a slot holding the position plus one (0:
// free). A key that is looked for along a prototype chain is mostly not there, which one or two slots tell.
struct PropIndex {
  std::vector<std::uint32_t> slots;  // a power of two of them, at most half in use
  static std::size_t hash(const GcObj* key) {
    std::uint32_t h = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(key) >> 3) * 0x9e3779b1u;
    return h ^ h >> 15;
  }
  void put(const GcObj* key, std::uint32_t at) {  // KEY is not there yet
    std::size_t mask = slots.size() - 1, i = hash(key) & mask;
    while (slots[i]) i = (i + 1) & mask;
    slots[i] = at + 1;
  }
  void build(const PropList& props) {
    std::size_t n = 32;
    while (n < props.size() * 3) n *= 2;
    slots.assign(n, 0);
    for (std::size_t i = 0; i < props.size(); i++) put(props[i].key, static_cast<std::uint32_t>(i));
  }
  Prop* find(PropList& props, const GcObj* key) const {
    std::size_t mask = slots.size() - 1;
    for (std::size_t i = hash(key) & mask; slots[i]; i = (i + 1) & mask)
      if (props[slots[i] - 1].key == key) return &props[slots[i] - 1];
    return nullptr;
  }
};

// A private member's: no integrity level reaches it.
inline bool is_private(const Prop& p) { return p.key->gk == G_SYM && static_cast<Symbol*>(p.key)->priv; }

// (aligned as a Prop: the room behind an Object starts at its end, also where a pointer is 4 bytes and a Value's double 8)
struct alignas(Prop) Object : GcObj {
  Class cls = C_OBJECT;
  bool extensible : 1;
  bool in_chain : 1;  // LOOK_CACHE looked through it: a change of its keys or its prototype empties the cache
  bool is_proxy : 1;  // a Function made by `new Proxy` (nfcast_js_proxy.cpp)
  std::uint8_t room : 5;  // a plain Object: how many properties the block it is in has room for, behind it
  // SHAPE: objects of one shape have the same keys at the same positions of `props`. 0: nothing is known (functions, an
  // object that lost a key or has very many).
  std::uint32_t shape = 0;
  Object* proto = nullptr;
  PropList props;
  PropIndex* index = nullptr;
  Object() : extensible(true), in_chain(false), is_proxy(false), room(0) {}
};
enum : int { kMaxRoom = static_cast<int>((kCellMax - sizeof(Object)) / sizeof(Prop)) };
static_assert(sizeof(Object) % alignof(Prop) == 0 && kMaxRoom < 32, "the room behind an Object");
inline Value ov(Object* o) { return mk(T_OBJ, o); }
inline Object* as_obj(Value v) { return static_cast<Object*>(v.p); }

// Array and arguments objects: dense elements, a hole is T_UNINIT.
struct Array : Object {
  Values elems;
  bool sparse = false;  // some index properties are in `props`: accessors, or data with attributes
  bool frozen = false;  // Object.freeze: the elements and the length are read-only
  bool fixed_len = false;  // the length is read-only: no element past it can be added
  bool sealed = false;  // Object.seal: the elements cannot be deleted
  bool mapped = false;  // MapArgs
};

struct Cell;
// MAPPED_ARGS: an arguments object whose first elements are the function's parameters. It is `sparse`, so that nothing but
// the property operations touches the elements; those bring them up to date with sync_args and write through.
struct MapArgs : Array {
  std::vector<Cell*> map;  // by index, null once cut off
};
void sync_args(Array* a);

// A BigInt value (nfcast_js_bigint.cpp): the magnitude in 32-bit limbs, least significant first.
struct BigIntObj : GcObj {
  bool neg = false;
  std::vector<std::uint32_t> d;
};

struct Wrapper : Object {  // Boolean, Number, String, Symbol, BigInt objects
  Value prim;
};

struct HostObj : Object {
  HostClass* hcls = nullptr;
  void* data = nullptr;
};

struct MapObj : Object {  // Map and Set (values unused): entries in insertion order, a deleted one has an uninit key
  struct Entry {
    Value k, v;
  };
  std::vector<Entry> entries;
  std::unordered_multimap<std::uint64_t, std::uint32_t> index;
  std::size_t live = 0;
};

// IT_USER: an iterator object of the program (target), stepped through its next method (keys[0]).
enum IterMode : std::uint8_t { IT_ARRAY, IT_STRING, IT_MAP, IT_KEYS, IT_USER, IT_TYPED };
enum IterWhat : std::uint8_t { IW_KEYS, IW_VALUES, IW_ENTRIES };

struct IterObj : Object {
  IterMode mode = IT_ARRAY;
  IterWhat what = IW_VALUES;
  Value target;
  std::size_t pos = 0;
  Values keys;  // IT_KEYS: a for-in's snapshot
  bool done = false;        // IT_USER: it ended or threw: not to be closed
};

enum Op : std::uint8_t {
#define NFCAST_JS_OPS(X)                                                                                                     \
  X(PUSH_CONST) X(PUSH_INT) X(PUSH_UNDEF) X(PUSH_NULL) X(PUSH_TRUE) X(PUSH_FALSE) X(PUSH_THIS)                              \
  X(POP) X(DUP) X(DUP2) X(PICK) X(SWAP) X(ROT3) X(ROT4)                                                                              \
  X(GET_LOCAL) X(GET_CELL) X(SET_LOCAL) X(SET_CELL) X(INIT_LOCAL) X(INIT_CELL) X(INIT_SLOT) X(NEW_CELL) X(FRESH_CELL) X(NOP) \
  X(GET_UPVAL) X(SET_UPVAL) X(GET_GLOBAL) X(SET_GLOBAL) X(DEF_GLOBAL) X(DECL_GLOBAL) X(TYPEOF_GLOBAL)                       \
  X(GET_PROP) X(SET_PROP) X(GET_ELEM) X(SET_ELEM) X(GET_METHOD) X(GET_METHOD_ELEM) X(DELETE_PROP) X(DELETE_ELEM)            \
  X(GET_SUPER) X(GET_SUPER_METHOD) X(GET_SUPER_ELEM) X(SUPER_BASE) X(SET_SUPER) X(SET_SUPER_ELEM) X(PUSH_NEW_TARGET) \
  X(ADD) X(SUB) X(MUL) X(DIV) X(MOD) X(POW) X(BAND) X(BOR) X(BXOR) X(SHL) X(SHR) X(USHR)                                    \
  X(EQ) X(NE) X(SEQ) X(SNE) X(LT) X(LE) X(GT) X(GE) X(IN) X(INSTANCEOF)                                                      \
  X(NOT) X(NEG) X(PLUS) X(BNOT) X(TYPEOF) X(INC) X(DEC) X(TONUM) X(TOSTR) X(CONCAT)                                                    \
  X(JMP) X(JMP_F) X(JMP_T) X(JMP_F_KEEP) X(JMP_T_KEEP) X(JMP_NN_KEEP) X(OPT_JMP)                                             \
  X(CALL) X(NEW) X(CALL_SPREAD) X(NEW_SPREAD) X(SUPER_PARENT) X(SUPER_CALL) X(SUPER_CALL_SPREAD) X(RETURN) X(RETURN_UNDEF) X(THROW)          \
  X(NEW_OBJECT) X(NEW_ARRAY) X(ARRAY_PUSH) X(ARRAY_HOLE) X(ARRAY_SPREAD) X(TO_ARRAY) X(SLICE_FROM)                           \
  X(INIT_PROP) X(INIT_ELEM) X(DEFINE_MEMBER) X(OBJ_SPREAD) X(SET_PROTO) X(OBJ_REST) X(CHECK_OBJ)                             \
  X(CLOSURE) X(MAKE_CLASS) X(TRY_PUSH) X(TRY_POP) X(FOR_IN_INIT) X(FOR_IN_NEXT) X(FOR_OF_INIT) X(FOR_OF_NEXT) X(THROW_CONST) \
  X(GET_PRIVATE) X(SET_PRIVATE) X(GET_PRIVATE_METHOD) X(HAS_PRIVATE) X(DEFINE_PRIVATE) X(NEW_PRIVATE) X(INIT_FIELDS) X(SET_FIELDS) \
  X(STATIC_FIELD) X(STATIC_BLOCK) X(SET_HOME) X(TO_PROPKEY) X(YIELD) X(DELEGATE) X(GET_HELPER) X(CHECK_ITER_RESULT) \
  X(ITER_OPEN) X(ITER_STEP) X(ITER_REST) X(ITER_DONE) X(ITER_CLOSE) X(NEW_REGEX) X(GEN_START) X(DIRECT_EVAL) X(HAS_WITH) X(DECL_EVAR) X(FRAME_THIS) X(INIT_THIS) X(TO_OBJECT) \
  X(ADELEG_CALL) X(ADELEG_END) X(ADELEG_CAUGHT) \
  X(JF_LT) X(JF_LE) X(JF_GT) X(JF_GE) X(INC_LOCAL) X(INC_CELL) X(TO_KEY) X(GDECL) X(INIT_LEX) X(IS_THROW) X(DELETE_GLOBAL)                                                      \
  /* Fused pairs (Compiler::fuse): the first instruction of a pair, rewritten to do the work of both when that needs no  \
     more than a look at the operands; the second one stays where it was and is skipped then, and run as it is otherwise. */ \
  X(PUT_LOCAL) X(GET_LOCAL2) X(LOCAL_PROP) X(LOCAL_METHOD) X(THIS_PROP)                                                      \
  X(ADD_INT) X(SUB_INT) X(BAND_INT) X(BOR_INT) X(BXOR_INT) X(SHL_INT) X(SHR_INT) X(USHR_INT) X(LT_INT) X(SEQ_INT) \
  X(MUL_INT) X(MOD_INT) X(ADD_PUT) X(LOCALS_JF_LT) X(LOCAL_INT_JF_LT) X(LOCALS_ELEM) X(PUT_PROP) X(LOCALS_IN_JF) \
  X(INC_JMP) X(POST_INC) X(LOCAL_INT_ELEM) X(THIS_METHOD) \
  X(AOT) /* an entry of the function's lowered code (FuncAot), written over the instruction that was there */
#define X(n) OP_##n,
  NFCAST_JS_OPS(X)
#undef X
  OP_COUNT
};

struct Ins {
  std::uint8_t op;
  std::int32_t a, b;
};

enum FuncKind : std::uint8_t { F_NORMAL, F_ARROW, F_METHOD, F_CLASS_BASE, F_CLASS_DERIVED, F_NATIVE, F_BOUND };

struct UpvalDesc {
  bool from_local;  // the enclosing function's local slot (a cell), else its upvalue
  int index;
};

struct RegexProg;
struct FuncProto;
struct Frame;
struct StateImpl;

// Lowered code (nfcast_js_aot.hpp): a C++ function that runs a frame from the instruction AT until control leaves it.
enum AotExit : int {
  A_INTERP,  // the evaluator runs the instruction at f->pc (the original one, where an entry was written over it)
  A_RELOAD,  // another frame is on top: go on there
  A_THROW,   // an exception is pending
  A_RETURN   // the function returned aot_ret
};
typedef int (*AotFn)(StateImpl& I, Frame* f, int at);
struct FuncAot {
  AotFn fn = nullptr;
  std::vector<std::uint8_t> ops;  // the original opcodes
};

struct FuncProto : GcObj {
  std::vector<Ins> code;
  std::vector<int> lines;  // per instruction
  Values consts;
  std::vector<FuncProto*> protos;
  std::vector<UpvalDesc> upvals;
  std::vector<int> cellvars;  // slots initialized at entry that closures capture: wrapped in cells at entry
  int nparams = 0;            // positional parameter slots (0..nparams-1)
  int length = 0;             // the function's `length`
  int nlocals = 0;
  int max_stack = 0;
  int need = 0;  // the stack slots a call must find free after its arguments' start
  std::vector<int> mapped_params;  // MAPPED_ARGS: the parameters the arguments object shares
  bool builtin = false;   // the prelude's
  bool unmapped = false;  // its parameter list is not simple: `arguments` is as in strict code
  int rest_slot = -1, args_slot = -1, self_slot = -1, this_slot = -1;  // this_slot: DERIVED_THIS
  std::uint8_t fkind = F_NORMAL;
  bool strict = false;
  bool is_script = false;
  bool is_generator = false, is_async = false;
  bool plain = false;  // PLAIN_CALL
  std::uint8_t made = 0;  // how many properties the last object that `new` made with it had when it returned
  AotFn direct = nullptr;  // the lowered code, when the function is `plain` and it can be entered at the start
  // A call written `eval(...)`: the variables in scope there, for the code a direct eval compiles against them.
  struct EvalSite {
    std::vector<int> names;        // consts
    std::vector<UpvalDesc> where;  // each name's cell: a local slot of this function, or one of its upvalues
    std::vector<std::uint8_t> kinds;
    std::vector<int> levels;         // the scope each name is in, 0 the innermost
    std::vector<std::uint8_t> own;   // 1: a variable of the function the call is in, 2: a lexical one
    std::vector<std::pair<int, int>> withs;  // scopes with an object: the level and the name of the variable holding it
    int evars = -1;                  // EVAL_VARS: the name of the variable holding the object for the eval's own variables
    bool global_code = false, in_function = false, super_prop = false, super_call = false, no_arguments = false;
    std::unordered_map<std::u16string, FuncProto*> cache;  // EVAL_CACHE: what the site has evaluated, compiled (a damage formula, over and over)
    std::vector<int> param_names;  // a site in a parameter's default: the names a `var` of the eval may not take
  };
  std::vector<EvalSite> eval_sites;
  std::unordered_map<int, RegexProg*> regexes;  // by instruction: the programs of the regular expression literals that ran
  Str* name = nullptr;
  Str* label = nullptr;  // for a stack trace, when it has no name: the property it was first assigned to
  std::shared_ptr<std::string> filename;
  std::u16string at;  // its line in a stack trace up to the line number, once it was in one
  std::shared_ptr<std::string> referrer;  // the file an import() in this code is relative to (an eval's code: its caller's)
  std::shared_ptr<std::string> source;  // with src_pos / src_end, the function's text for toString
  int src_pos = -1, src_end = -1;
  std::unique_ptr<FuncAot> aot;  // set when a registered table has this function's code
};

struct Ast;
struct Module;

// A compiled module: its variables live in cells that the two functions (and the modules importing them) share.
struct ModuleCode {
  FuncProto* init = nullptr;          // makes the top-level function declarations, when the module is linked
  FuncProto* body = nullptr;          // the rest, when it is evaluated
  std::vector<std::u16string> names;  // the variables, by the slot the functions' upvalues name
  std::vector<std::uint8_t> kinds;    // 0 starts undefined, 1 uninitialized, 2 an import, 3 import.meta
};

struct Function : Object {
  std::uint8_t fkind = F_NORMAL;
  bool ctor = true;           // F_NATIVE: `new` may call it
  std::uint16_t realm = 0;    // REALM
  bool materialized = false;  // `length`, `name` and `prototype` are made at the first property operation on the function
  FuncProto* code = nullptr;
  std::vector<Cell*, CellAlloc<Cell*>> upvals;
  NativeFn native = nullptr;
  void* data = nullptr;
  int length = 0;
  Str* name = nullptr;
  Value bound_this;        // F_ARROW: the `this` it closed over; F_BOUND: the bound one
  Object* home = nullptr;  // methods: the object `super` starts from
  Function* target = nullptr;  // F_BOUND
  Function* fields = nullptr;  // a class constructor: what initializes an instance's fields and private methods
  Values bound_args;
};

// What the caller does with a frame's result.
// R_REALMS: R_NORMAL where there is more than one realm, for the return to go the way that enters the caller's.
enum RetKind : std::uint8_t { R_NORMAL, R_SUPER, R_DISCARD, R_FOROF, R_REALMS };

// A compiled regular expression (nfcast_js_regex.cpp).
// The most elements an array holds (dense: 1 GB of them): more is a RangeError, not a failed allocation.
constexpr std::uint32_t kMaxElems = 1u << 26;
constexpr std::size_t kMaxStr = std::size_t(1) << (sizeof(void*) == 4 ? 27 : 28);  // a string's length: one that grows takes thrice its size, and wasm has 2 GiB

struct RegexProg;
// Null with ERR set when PATTERN / FLAGS is not a regular expression.
RegexProg* regex_compile(std::u16string_view pattern, std::u16string_view flags, std::string& err);
void regex_free(RegexProg* p);
int regex_groups(const RegexProg* p);  // with group 0
const std::vector<std::pair<std::u16string, int>>& regex_names(const RegexProg* p);
// A match starting exactly at AT: CAPS gets each group's start and end (-1: it did not take part).
bool regex_search(RegexProg* p, std::u16string_view s, std::size_t from, bool sticky, std::vector<int>& caps);

struct ArrayBufferObj : Object {
  std::vector<std::uint8_t> bytes;
  bool detached = false;
  bool immutable = false;
  bool shared = false;     // a SharedArrayBuffer: it grows instead of resizing and is never detached
  double max_length = -1;  // resizable up to this many bytes; -1: fixed
};

// The element kinds of a typed array; the last two hold BigInts.
enum TaKind : std::uint8_t { K_I8, K_U8, K_U8C, K_I16, K_U16, K_I32, K_U32, K_F32, K_F64, K_F16, K_I64, K_U64, K_COUNT };

struct TypedArrayObj : Object {
  ArrayBufferObj* buf = nullptr;
  std::size_t offset = 0;
  std::ptrdiff_t length = 0;  // in elements; -1: as many as the buffer has from `offset` (a resizable buffer)
  std::uint8_t kind = 0;
};

// Whether O may lose its extensibility: a typed array whose elements can come and go may not.
inline bool ta_fixed_length(Object* o) {
  if (o->cls != C_TYPEDARRAY) return true;
  TypedArrayObj* t = static_cast<TypedArrayObj*>(o);
  return t->length >= 0 && (t->buf->max_length < 0 || t->buf->shared);
}

struct DataViewObj : Object {
  ArrayBufferObj* buf = nullptr;
  std::size_t offset = 0;
  std::ptrdiff_t length = 0;  // in bytes; -1: to the end of a resizable buffer
};

// nfcast_js_typed.cpp: a typed array's length now (0 when detached or out of bounds) and its elements.
bool ta_out_of_bounds(TypedArrayObj* t);
std::size_t ta_length(Object* o);
bool is_ta_length(Value getter);  // the built-in getter of length
bool ta_can_freeze(Object* o);  // no elements now nor later, or an immutable buffer
bool ta_get_index(StateImpl& I, Object* o, std::uint32_t i, Value& out);  // false: no such element
bool ta_put_index(StateImpl& I, Object* o, std::uint32_t i, Value v);  // false: the conversion threw
void init_lib_typed(StateImpl& I);

struct RegexObj : Object {
  RegexProg* prog = nullptr;
  Str *source = nullptr, *flags = nullptr;
  bool subclass = false;  // made for a new.target other than RegExp: compile() refuses it
  std::uint16_t realm = 0;  // as it refuses one of another realm
};

// What OP_GDECL does with a top-level name of a script (GlobalDeclarationInstantiation): first the checks of every name,
// then the bindings.
enum GlobalDecl { GD_CHECK_LEX, GD_CHECK_VAR, GD_CHECK_FUNC, GD_LET, GD_CONST, GD_VAR, GD_EVAL_VAR, GD_ANNEX_B, GD_EVAL_ANNEX_B };

// A generator, or the activation of an async function: its frame while it is not running.
enum GenState : std::uint8_t { G_START, G_SUSPENDED, G_RUNNING, G_DONE };

struct GenObj : Object {
  struct SavedHandler {
    int pc, sp;  // offsets: into the code, and from the bottom of `stack`
    bool finally;
  };
  Function* fn = nullptr;
  Values stack;  // the callee and `this` slots, the locals, the operands
  std::vector<SavedHandler> handlers;
  int pc = 0;
  Value thisv, new_target;
  GenState state = G_START;
  bool is_async = false;    // an async function: `await` suspends it, its completion settles `resolve` / `reject`
  bool raw = false;         // what yield* passes on is the delegate's own result object
  bool delegating = false;  // suspended in yield*: the delegate is the top of `stack`
  int delegate_exit = 0;
  Value ret;                // the value of a return() making its way out through finally blocks
  Value resolve, reject;
  // An async generator: next / throw / return queue a request and give its promise; one request runs at a time.
  struct Request {
    int mode;
    Value v, resolve, reject;
  };
  bool agen = false;
  bool yielding = false;  // an async generator's: suspended at a yield (not in a yield*)
  bool awaiting = false;  // suspended at an await (not at a yield): a settled promise resumes it, not a request
  std::vector<Request> queue;
};

struct Frame {
  Function* fn;
  FuncProto* code;
  const Ins* pc;
  Value* base;  // the locals; base[-2] is the callee, base[-1] the call's `this` slot
  Value thisv;
  Value new_target;
  RetKind rk;
  bool construct;  // the result is `this` unless the function returns an object
  bool entry;      // the bottom frame of a run(): returning from it returns to C
  bool is_gen;     // gen is not null
  // A frame of a plain call, whose result goes on the caller's stack: rk, construct, entry and is_gen, read at once, are 0.
  bool plain_return() const {
    static_assert(R_NORMAL == 0 && sizeof(RetKind) == 1 && sizeof(bool) == 1, "plain_return reads four bytes");
    std::uint32_t all;
    std::memcpy(&all, &rk, sizeof all);
    return all == 0;
  }
  int aux;         // R_FOROF: the loop's exit
  GenObj* gen;     // the generator this frame is the running activation of
};

struct Handler {
  Frame* frame;
  const Ins* pc;
  Value* sp;
  bool finally;  // a finally block's handler: it also sees a generator's return()
};

// A property key: an array index, or an atom / Symbol.
struct Key {
  bool is_index = false;
  std::uint32_t index = 0;
  GcObj* atom = nullptr;
};

struct U16Hash {
  std::size_t operator()(std::u16string_view s) const {
    std::uint32_t h = 2166136261u;
    for (char16_t c : s) h = (h ^ c) * 16777619u;
    return h;
  }
};

// REALM: a global object with its own built-ins. StateImpl has those of the running code as its base; the others wait in
// StateImpl::realms, and entering a function of another realm swaps them (enter_realm).
struct Intrinsics {
  bool has_temporal = false;  // see want_temporal
  Object *global = nullptr, *object_proto = nullptr, *function_proto = nullptr, *array_proto = nullptr, *error_proto = nullptr,
         *string_proto = nullptr, *number_proto = nullptr, *boolean_proto = nullptr, *symbol_proto = nullptr, *bigint_proto = nullptr,
         *map_proto = nullptr, *set_proto = nullptr, *iter_proto = nullptr,  // the array iterators'
         *map_iter_proto = nullptr, *set_iter_proto = nullptr, *string_iter_proto = nullptr;
  std::vector<std::pair<std::string, Object*>> error_protos;  // "TypeError" -> TypeError.prototype
  // THROWER: %ThrowTypeError%, and the accessor made of it that every strict arguments object has as `callee`.
  Function* thrower = nullptr;
  Accessor* thrower_acc = nullptr;
  // SCRIPT_LEX: the scripts' top-level let, const and class: names all scripts see that are not the global object's
  // properties. A value still uninit is in its dead zone; a const has no P_WRITABLE. Entries are never removed.
  Object* lexicals = nullptr;
  Object* array_fn = nullptr;  // the Array constructor
  bool object_proto_indexed = false;  // Object.prototype or Array.prototype got an index property: holes may inherit
  Value string_values;
  Value array_values;  // Array.prototype.values, an arguments object's Symbol.iterator
  std::uint32_t objproto_gen = 1, objproto_seen = 0;
  bool objproto_indexed = false;
  // what generator, async and async generator functions inherit from (%GeneratorFunction.prototype% and the like)
  Object *generator_function_proto = nullptr, *async_function_proto = nullptr, *async_generator_function_proto = nullptr;
  Object *generator_proto = nullptr, *async_generator_proto = nullptr, *regexp_proto = nullptr;
  Object* date_proto = nullptr;
  Function* proxy_fn = nullptr;  // the Proxy constructor
  Function* eval_fn = nullptr;  // the intrinsic eval: a call written eval(...) that reaches it is a direct eval
  Object *arraybuffer_proto = nullptr, *sharedbuffer_proto = nullptr, *typed_proto = nullptr, *dataview_proto = nullptr;
  std::vector<Object*> typed_protos, typed_ctors;
  Object* generics = nullptr;  // the prelude's array methods for receivers that are not arrays
  struct RxWatch {
    Str* key;
    GcObj* fn;
    std::uint32_t at;  // where the property is in RegExp.prototype's list
  };
  // RegExp.$1, lastMatch and the rest: the string and the captures of the last match, and RegExp.input as assigned.
  Str *rx_last = nullptr, *rx_input = nullptr;
  std::vector<int> rx_last_caps;
  std::vector<RxWatch> rx_orig;  // see PRISTINE (nfcast_js_regex.cpp)
  // Calls F with every Object* field (the vectors' too), in an order that is the same for every realm.
  template <class F>
  void each_object(F f) {
    Object** fields[] = {&global, &object_proto, &function_proto, &array_proto, &error_proto, &string_proto, &number_proto, &boolean_proto,
                         &symbol_proto, &bigint_proto, &map_proto, &set_proto, &iter_proto, &map_iter_proto, &set_iter_proto, &string_iter_proto,
                         &lexicals, &array_fn, &generator_function_proto, &async_function_proto, &async_generator_function_proto,
                         &generator_proto, &async_generator_proto, &regexp_proto, &date_proto, &arraybuffer_proto, &sharedbuffer_proto,
                         &typed_proto, &dataview_proto, &generics};
    for (Object** p : fields) f(*p);
    for (auto& e : error_protos) f(e.second);
    for (Object*& p : typed_protos) f(p);
    for (Object*& p : typed_ctors) f(p);
  }
};

struct StateImpl : Intrinsics {
  State& S;
  explicit StateImpl(State& s) : S(s) {}
  std::vector<std::unique_ptr<Intrinsics>> realms;  // empty while there is one realm; the running realm's place is stale
  int realm = 0;                                    // which one runs
  void enter_realm(int to);
  int new_realm();  // makes one and returns its number; the running one stays
  bool foreign_array(Value v);  // V is the Array of another realm
  int realm_of(Object* fn);  // GetFunctionRealm; -1: a revoked proxy
  Intrinsics& intrinsics(int r) { return r == realm ? *this : *realms[r]; }
  Object* counterpart(Object* o, int r);  // the built-in object of realm R that O is in the running one
  struct KeepRealm {  // back to the realm that runs now when the scope is left
    StateImpl& I;
    int was;
    explicit KeepRealm(StateImpl& i) : I(i), was(i.realm) {}
    ~KeepRealm() {
      if (I.realm != was) I.enter_realm(was);
    }
  };

  // ---- heap ----
  std::vector<GcObj*> heap;  // the first nobjs are the objects there are: an array, so that the sweep can prefetch
  // The C stack used since the host entered the State (State::max_c_stack). The outermost CEntry is where that was.
  std::uintptr_t c_origin = 0;
  static std::uintptr_t c_here() {
#if defined(__GNUC__) || defined(__clang__)
    return reinterpret_cast<std::uintptr_t>(__builtin_frame_address(0));
#else
    volatile char probe = 0;
    return reinterpret_cast<std::uintptr_t>(&probe);
#endif
  }
  std::size_t c_stack_used() const {
    if (!c_origin) return 0;
    std::uintptr_t at = c_here();
    return at > c_origin ? at - c_origin : c_origin - at;
  }
  bool c_stack_low() const { return c_stack_used() > S.max_c_stack; }
  std::size_t c_stack_room() const {
    std::size_t used = c_stack_used();
    return used < S.max_c_stack ? S.max_c_stack - used : 1;
  }
  struct CEntry {
    StateImpl& I;
    bool outermost;
    explicit CEntry(StateImpl& i) : I(i), outermost(!i.c_origin) {
      if (outermost) I.c_origin = c_here();
    }
    ~CEntry() {
      if (outermost) I.c_origin = 0;
    }
  };
  std::size_t nobjs = 0, gc_threshold = 20000;
  std::size_t heap_check = 0;  // link() calls heap_full when nobjs reaches it: the array is full, or a collection is due
  std::size_t str_bytes = 0;  // of the strings made since the last collection: a few large ones are due one too
  bool gc_pending = false;  // a collection is due at the next safe point (always, with S.gc_stress)
  std::unordered_map<std::u16string_view, Str*, U16Hash> atoms;
  Values pins;
  std::vector<int> free_pins;
  std::vector<GcObj*> mark_stack;
  std::vector<GcObj*> perm;  // roots for good: the well-known atoms and symbols

  // ---- evaluator ----
  Value* stack = nullptr;
  Value* stack_end = nullptr;
  Value* sp = nullptr;
  Frame* frames = nullptr;
  Frame* fp = nullptr;  // the running frame; frames (the sentinel) when none
  Frame* frames_end = nullptr;
  Frame* deepest = nullptr;  // the last frame a call may be made from (max_depth when the run was entered)
  std::vector<Handler> handlers;
  int run_depth = 0;
  bool has_exc = false;
  Value exc;
  std::uint64_t rng = 0x2545f4914f6cdd1dull;  // Math.random
  bool strict_put = false;  // set by strict code for one put_prop: a write that cannot be made throws

  // ---- intrinsics ----
  Symbol *sym_iterator = nullptr, *sym_asyncIterator = nullptr, *sym_hasInstance = nullptr, *sym_toPrimitive = nullptr,
         *sym_toStringTag = nullptr, *sym_species = nullptr, *sym_isConcatSpreadable = nullptr, *sym_unscopables = nullptr;
  Symbol* sym_stack = nullptr;  // ERROR_STACK: the private name an error's trace is kept under
  Symbol* sym_rawjson = nullptr;  // marks what JSON.rawJSON made: the serializer writes its text as it is
  // Strings are iterated as they are unless String.prototype[Symbol.iterator] or its iterators' next was replaced.
  bool plain_string_iteration();
  bool compiling_prelude = false;  // see DIRECT_CALL (nfcast_js_compile.cpp)
  // PLAIN_PROTOS: whether Array.prototype and Object.prototype have no indexed property, so that a store to an
  // array's hole or just past its end cannot meet a setter. objproto_gen counts the changes to Object.prototype's list.
  bool plain_protos();
  // SHAPE. A key added to an object of shape FROM gives shape TO. Forgetting an entry only means that a new number is given
  // to the same keys. Keys are told by address, in shapes and in LOOK_CACHE alike.
  // Both tables have four places for an entry, I ^ 0..3: a new one takes a free place, or any in turn, and moves to the first
  // when it is found in the last two. Which entries fall together depends on addresses, and with one place two in use at
  // once would push each other out for ever. A table that is too small for what the program
  // uses is doubled: when it was filled twice over (LOOK_CACHE: since it was last emptied).
  struct ShapeStep {
    std::uint32_t from = 0, to = 0;
    GcObj* key = nullptr;
  };
  static constexpr std::size_t kShapeProps = 128, kMaxSteps = 4096, kMaxLooks = 8192;
  std::vector<ShapeStep> shape_steps = std::vector<ShapeStep>(512);
  std::size_t shape_mask = 511, shape_fills = 0;
  std::uint32_t last_shape = 1;  // 1: no keys
  // Shapes made one after the other differ by one, and strings allocated so by a constant: the parts must not just be added.
  static std::uint32_t mix(std::uint32_t shape, const void* a, const void* b) {
    std::uint32_t h = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(a) >> 3) * 0x9e3779b1u;
    h = ((h ^ h >> 15) + shape) * 0x85ebca6bu;
    h = (h ^ h >> 13 ^ static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(b) >> 3)) * 0xc2b2ae35u;
    return h >> 16;
  }
  std::uint32_t shape_with(std::uint32_t from, GcObj* key) {
    std::size_t i = mix(from, key, nullptr) & shape_mask;
    const ShapeStep& s = shape_steps[i];
    return s.from == from && s.key == key ? s.to : shape_step(i, from, key);
  }
  std::uint32_t shape_step(std::size_t i, std::uint32_t from, GcObj* key);
  // Adds KEY to an object literal being made if that is a step known from another object: then the object does not have the
  // key yet, and there is room and nothing else to keep up to date. False: nothing was done.
  bool add_known(Object* o, GcObj* key, Value v) {
    const ShapeStep& s = shape_steps[mix(o->shape, key, nullptr) & shape_mask];
    if (s.key != key || s.from != o->shape || !o->shape || o->in_chain || o->index || o->props.n == o->props.cap || o->props.n >= kShapeProps) return false;
    o->shape = s.to;
    o->props.p[o->props.n++] = Prop{key, P_DATA, v};
    return true;
  }
  // LOOK_CACHE: where a name is for a receiver of a shape and a prototype: in the receiver (HOLDER null), in an object of its
  // prototype chain, or nowhere (AT below 0). Shape 0: from the prototype on, the receiver's own keys are looked at first.
  // What the holder has there is read each time. A change of the keys or the prototype of an object on the way, and a
  // collection, raise look_gen.
  struct Look {
    std::uint32_t shape = 0, gen = 0;
    Object* proto = nullptr;
    Str* name = nullptr;
    Object* holder = nullptr;
    std::int32_t at = 0;
    bool is(std::uint32_t s, const Object* p, const Str* key, std::uint32_t g) const {
      return name == key && shape == s && proto == p && gen == g;
    }
  };
  std::vector<Look> looks = std::vector<Look>(512);
  std::size_t look_mask = 511, look_fills = 0;
  std::uint32_t look_gen = 1, fills_gen = 1;  // look_fills is of the generation fills_gen
  // null: not for the cache (a proxy on the way, `length`, a name like a number). O: the receiver, when it has a shape.
  const Look* look(std::uint32_t shape, Object* o, Object* proto, Str* name) {
    std::size_t i = mix(shape, name, proto) & look_mask;
    const Look* e = &looks[i];
    if (e->is(shape, proto, name, look_gen)) return e;
    const Look* second = &looks[i ^ 1];
    if (second->is(shape, proto, name, look_gen)) return second;
    return look_fill(i, shape, o, proto, name);
  }
  const Look* look_fill(std::size_t i, std::uint32_t shape, Object* o, Object* proto, Str* name);
  // The same for an instruction, which remembers the entry it used: site->b is then -1 less the entry's place.
  const Look* look(Ins* site, std::uint32_t shape, Object* o, Object* proto, Str* name) {
    if (site->b < 0) {
      const Look* e = &looks[static_cast<std::size_t>(-1 - site->b) & look_mask];
      if (e->is(shape, proto, name, look_gen)) return e;
    }
    const Look* e = look(shape, o, proto, name);
    if (e) site->b = -1 - static_cast<std::int32_t>(e - looks.data());
    return e;
  }
  // The same for what is above O in its chain. Null also when there is nothing above, or K is an index or a symbol.
  const Look* look_above(Object* o, const Key& k) {
    return k.is_index || !o->proto || k.atom->gk != G_STR ? nullptr : look(0, nullptr, o->proto, static_cast<Str*>(k.atom));
  }
  Str* char_atoms[256] = {};  // the strings of one Latin-1 character, the same way
  Str* int_atoms[1024] = {};  // the atoms of small index keys, made when first asked for and kept
  void chain_changed(Object* o) {
    if (o->in_chain) look_gen++;
  }
  void set_proto_of(Object* o, Object* proto) {
    chain_changed(o);
    o->proto = proto;
  }
  bool global_decl(Str* name, int what);  // GlobalDecl
  Str *a_caller = nullptr, *a_arguments = nullptr;
  std::vector<std::pair<Str*, Symbol*>> sym_registry;  // Symbol.for
  Symbol* sym_match = nullptr;
  std::vector<Symbol*> prelude_privs;  // the private names of the prelude's classes, every realm's: one knows the others' promises
  std::size_t next_priv = 0;           // while a prelude runs: which is next
  std::size_t main_privs = 0;          // how many are the main prelude's: Temporal's follow
  std::vector<Symbol*> sym_other;  // the well-known ones without a name here, in init_lib_more's order
  Values jobs;  // the promise job queue
  std::size_t job_head = 0;
  // Atomics.waitAsync's: settled by a notify, or once DEADLINE has passed (run_jobs looks).
  struct Waiter {
    Value buffer, resolve;
    double at, deadline;
  };
  std::vector<Waiter> waiters;
  Str *a_length, *a_prototype, *a_constructor, *a_name, *a_message, *a_stack, *a_toString, *a_valueOf, *a_next, *a_done,
      *a_value, *a_get, *a_set, *a_enumerable, *a_configurable, *a_writable, *a_empty, *a_undefined, *a_null, *a_true,
      *a_false, *a_object, *a_function, *a_number, *a_string, *a_boolean, *a_symbol, *a_callee, *a_toJSON, *a_proto,
      *a_index, *a_lastIndex, *a_groups, *a_input, *a_cause, *a_join;

  // ---- nfcast_js_obj.cpp: heap, strings, properties, conversions ----
  void link(GcObj* o, GcKind k) {
    o->gk = k;
    if (nobjs == heap_check) heap_full();
    heap[nobjs++] = o;
  }
  void heap_full();
  Str* new_str(std::u16string_view s);
  Str* new_str(std::u16string&& s);  // a long one is kept, not copied
  Str* new_str(const char16_t* s) { return new_str(std::u16string_view(s)); }
  Str* new_str(std::u16string_view a, std::u16string_view b);  // a + b
  Str* char_str(char16_t c);  // the string of one code unit
  Str* new_str_utf8(std::string_view s);
  Str* intern(std::u16string_view s);
  Str* intern_ascii(const char* s);
  Str* to_atom(Str* s);
  Symbol* new_symbol(Str* desc);
  // With room for that many properties in the object's own block (at most kMaxRoom: more are in a block of their own).
  Object* new_object(Object* proto, int room = 0);
  Object* new_object() { return new_object(object_proto); }
  // The constructor called as F is done: the next object it makes gets as much room as this one needed.
  static void constructed(Frame* f);
  Array* new_array(std::size_t n = 0);
  Str* new_rope(Str* a, Str* b);  // a + b, joined when read
  Str* key_name(const Key& k, const char* prefix);
  std::unordered_map<std::u16string, RegexProg*> regex_cache;
  RegexProg* regex_cached(std::u16string_view pattern, std::u16string_view flags, std::string& err);
  void regex_cache_clear();
  Function* new_function(std::uint8_t kind);
  Function* new_native(const char* name, NativeFn fn, int length, void* data = nullptr);
  Function* new_closure(FuncProto* p);
  Object* new_error(Object* proto, Str* msg);
  Wrapper* new_wrapper(Class c, Object* proto, Value prim);
  IterObj* new_iter(IterMode m, IterWhat w, Value target);
  void materialize(Function* f);
  void collect();
  void mark_value(Value v);
  void mark_obj(GcObj* o);
  void free_obj(GcObj* o);

  // Own properties by atom (no index keys, no specials).
  int aot_depth = 0;  // lowered functions running that a lowered function called (nfcast_js_aot.cpp, aot_call)
  Value aot_ret;  // what lowered code returned (A_RETURN), and its slow paths' results (nfcast_js_aot.hpp)
  bool aot_binary(int op, Value a, Value b);  // OP_ADD and the relational operators in full: into aot_ret; false: threw
  Function* make_closure(Frame* f, int proto);  // OP_CLOSURE
  Str* type_name(Value v);                      // OP_TYPEOF
  Prop* find_own(Object* o, GcObj* key);
  // A typed array's key that is a number's text ("1.5", "-0", "NaN", an index past 2^32) without being a valid index:
  // an element the array has not and never will, not a property (CanonicalNumericIndexString).
  bool ta_no_element(Object* o, const Key& k);
  // OP_GET_PROP / OP_SET_PROP on an object when a look at its properties (and, to read, its prototypes') settles it;
  // false: the general path. SITE is the instruction, whose `b` remembers where the receiver had the property.
  bool not_plain(Object* o, Str* name);
  bool get_named_prim(Value b, Str* name, Value& out);
  bool get_named(Object* o, Str* name, Ins* site, Value& out);
  int hidden_names = 0;  // the compiler's counter for the names of its hidden variables
  bool set_named(Object* o, Str* name, Ins* site, Value v);
  // OP_SET_PROP when it adds a property to an ordinary object that nothing on its prototype chain has a say in.
  bool add_named(Object* o, Str* name, Value v);
  Prop* add_prop(Object* o, GcObj* key, Value v, std::uint8_t flags);
  void remove_prop(Object* o, GcObj* key);
  void set_data(Object* o, Str* key, Value v, std::uint8_t flags = P_DATA);  // define or overwrite, for setup code
  void set_data(Object* o, const char* key, Value v, std::uint8_t flags = P_WRITABLE | P_CONFIG);
  void def_native(Object* o, const char* name, NativeFn fn, int length);
  void def_getter(Object* o, const char* name, NativeFn fn);
  Value get_data(Object* o, Str* key);  // an own data property's value, else undefined (no getters run)

  // Keys.
  bool to_key(Value v, Key& k);  // false when ToPropertyKey threw
  Key key_of(Str* s);            // an index when S is a canonical array index
  Key key_atom(GcObj* a) {
    Key k;
    k.atom = a;
    return k;
  }
  Key key_index(std::uint32_t i) {
    Key k;
    k.is_index = true;
    k.index = i;
    return k;
  }
  GcObj* atom_of(const Key& k);  // the atom of an index key ("12")
  Value key_value(const Key& k);

  // Property operations. `get_own` returns 0 absent, 1 data (OUT), 2 accessor (OUT an Accessor).
  int get_own(Object* o, const Key& k, Value& out, std::uint8_t* flags = nullptr);
  // 0 absent (OUT undefined), 1 a value, 2 a getter to call with BASE as `this` (only when GETTER is given; else it is
  // called here), -1 threw.
  int get_prop(Value base, const Key& k, Value& out, Value* getter = nullptr);
  // The same from O up its prototype chain, with RECEIVER as the getter's `this`.
  int get_from(Object* o, const Key& k, Value receiver, Value& out, Value* getter = nullptr);
  // 1 stored, 2 a setter to call (only when SETTER is given), -1 threw.
  int put_prop(Value base, const Key& k, Value v, Value* setter = nullptr);
  bool get(Value base, GcObj* atom, Value& out) { return get_prop(base, key_atom(atom), out) >= 0; }
  bool put(Value base, GcObj* atom, Value v) { return put_prop(base, key_atom(atom), v) >= 0; }
  bool put_strict(Value base, const Key& k, Value v);  // a refused write throws
  // Whether Object.prototype or Array.prototype has an index property, which an array's hole then reads as.
  bool proto_indexed() const { return object_proto_indexed || static_cast<Array*>(array_proto)->sparse || !static_cast<Array*>(array_proto)->elems.empty(); }
  Object* iter_proto_of(IterObj* it);
  // Whether walking V needs no call: its iterator and that iterator's `next` are the built-in ones.
  bool plain_iteration(Object* o);
  bool proxy_live(Object* o);  // false, with a TypeError: O is a revoked proxy
  bool native_next(Object* proto, Value fn);  // FN is the `next` PROTO, an iterator prototype, was made with
  bool has_prop(Object* o, const Key& k) { return has_prop3(o, k) > 0; }
  int has_prop3(Object* o, const Key& k);  // -1: a proxy's trap threw
  // Proxy: the prelude's HELPER called with the proxy's target, its handler and EXTRA.
  bool px_call(Object* proxy, const char* helper, const Value* extra, int n, Value& out);
  int px_get_own(Object* o, const Key& k, Value& out, std::uint8_t* flags);
  int px_set(Object* o, const Key& k, Value v, Value receiver);  // 1 written, 0 refused, -1 threw
  bool get_proto(Object* o, Object*& out);
  bool is_array_deep(Value v, bool& out);  // IsArray: through proxies
  // BigInt (nfcast_js_bigint.cpp).
  bool bigint_from_text(std::u16string_view text, Value& out);  // false: not a BigInt's text (nothing is thrown)
  bool bigint_from_double(double d, Value& out);                  // D is an integer
  bool bigint_from_i64(std::int64_t v, bool is_signed, Value& out);
  std::uint64_t bigint_to_u64(Value v);  // modulo 2^64
  Str* bigint_to_str(Value v, int radix);
  double bigint_to_double(Value v);
  bool bigint_truthy(Value v);
  int bigint_compare(Value a, Value b);  // A a BigInt, B a BigInt or a Number: -1, 0, 1, or 2 for NaN
  bool bigint_binary(int op, Value a, Value b, Value& out);
  bool bigint_unary(int op, Value v, Value& out);
  bool bigint_wrap(Value v, double bits, bool is_signed, Value& out);
  bool to_numeric(Value v, Value& out);  // a Number or a BigInt
  bool to_bigint(Value v, Value& out);
  bool has_own(Object* o, const Key& k);
  bool delete_prop(Object* o, const Key& k, bool& ok);
  // Defines or redefines an own property (Object.defineProperty without the validation of the old attributes).
  bool define_own(Object* o, const Key& k, Value v, std::uint8_t flags);
  bool own_keys(Object* o, Values& out, bool only_enumerable, bool strings, bool symbols);  // false: a proxy's trap threw
  bool set_array_length(Array* a, Value v, bool& ok);  // OK: false when it had to stop at an element that cannot go, or is read-only
  Object* proto_of(Value v);  // where the lookup of a primitive's properties starts; null for undefined / null

  // Conversions; a bool result is false when JavaScript threw.
  bool truthy(Value v);
  bool to_primitive(Value v, int hint, Value& out);  // hint: 0 default, 1 number, 2 string
  bool to_number(Value v, double& out);
  bool to_str(Value v, Str*& out);
  bool to_object(Value v, Object*& out);
  bool to_int32(Value v, std::int32_t& out);
  bool to_integer(Value v, double& out);  // ToIntegerOrInfinity
  Str* num_to_str(double d);
  double str_to_num(std::u16string_view s);
  bool strict_equals(Value a, Value b);
  bool same_value_zero(Value a, Value b);
  bool loose_equals(Value a, Value b, bool& out);
  const char* type_of(Value v);
  bool is_callable(Value v) { return v.t == T_OBJ && as_obj(v)->cls == C_FUNCTION; }
  bool is_array(Value v) { return v.t == T_OBJ && as_obj(v)->cls == C_ARRAY; }
  std::string inspect(Value v, int depth = 0);  // console.log's rendering
  // Appends what iterating V yields. Arrays, strings, Maps, Sets and their iterators are walked here; other iterables
  // through their Symbol.iterator protocol.
  bool iterate(Value v, Values& out);
  // One step of a built-in iterator: DONE, or OUT.
  bool iter_step(IterObj* it, Value& out, bool& done);
  // An iterator record for what V iterates as (destructuring): built-in ones are walked without calls.
  // Whether A's elements are its indices below `length`: an arguments object's `length` may be set to anything.
  bool elems_exact(Array* a) {
    if (a->cls != C_ARGUMENTS) return true;
    Prop* p = find_own(a, a_length);
    return p && p->v.t == T_NUM && p->v.n == static_cast<double>(a->elems.size());
  }
  bool iter_open(Value v, IterObj*& out);
  // One step of a record, calling the program's next() for IT_USER (false when it threw).
  bool iter_next(IterObj* it, Value& out, bool& done);
  // Calls the iterator's return() if it has one. QUIET drops what return() throws (the loop is already throwing).
  bool iter_close(Value it, bool quiet);

  // Errors: each returns false with the exception pending.
  bool throw_value(Value v);
  bool throw_error(const char* type, const char* fmt, ...)
#if defined(__GNUC__)
      __attribute__((format(printf, 3, 4)))
#endif
      ;
  bool throw_type(const char* fmt, ...)
#if defined(__GNUC__)
      __attribute__((format(printf, 2, 3)))
#endif
      ;
  Object* error_proto_of(std::string_view type);
  void stack_trace(std::u16string& r);  // appends the frames
  Result error_result();

  // ---- nfcast_js_compile.cpp ----
  // The script's code, or null with the SyntaxError pending.
  FuncProto* compile(std::string_view src, std::string_view filename, bool is_eval = false);
  // SCRIPT_CACHE: the short sources compile() has seen, compiled (a host's probe, run every frame). The key is the realm
  // (its instructions may remember lookups in the global object), the kind, the file name and the text.
  std::unordered_map<std::string, FuncProto*> scripts;
  // Makes the global Temporal if SRC, about to be compiled, mentions it (Date.prototype.toTemporalInstant too).
  void want_temporal(std::string_view src);
  void make_temporal();
  std::vector<Module*> modules;  // every module loaded (nfcast_js_module.cpp), kept for the State's life
  void mark_modules();
  void free_modules();
  bool compile_module(std::string_view src, std::string_view filename, Ast& ast, ModuleCode& out);
  // The code of a direct eval at SITE of CALLER: a function whose upvalues are the site's variables, in the site's order.
  FuncProto* compile_eval(std::string_view src, FuncProto* caller, const FuncProto::EvalSite& site, bool& keep);

  // ---- nfcast_js_vm.cpp ----
  void ensure_stack();
  // Calls FN on the C stack (a nested run): false when it threw.
  bool call(Value fn, Value thisv, const Value* args, int n, Value& out);
  bool construct(Value fn, const Value* args, int n, Value& out, Value new_target = Value::uninit());
  // The call at the top of the stack ([fn, this, args...]): a native runs at once, a closure gets a frame.
  bool do_call(int nargs, RetKind rk, bool construct, Value new_target, int aux = 0);
  // PLAIN_CALL: enters a function that has nothing to set up but its frame; do_call has every other kind (false: nothing done).
  bool enter_plain(Value callee, int n) {
    if (callee.t != T_OBJ || as_obj(callee)->cls != C_FUNCTION) return false;
    Function* fn = static_cast<Function*>(as_obj(callee));
    FuncProto* p = fn->code;
    Value* argv = sp - n;
    bool arrow = fn->fkind == F_ARROW;
    if ((fn->fkind != F_NORMAL && fn->fkind != F_METHOD && !arrow) || !p->plain || !(arrow || p->strict || argv[-1].t == T_OBJ || argv[-1].is_nullish()) ||
        fp + 1 >= frames_end || fp - frames >= S.max_depth || argv + p->nlocals + p->max_stack + 12 > stack_end)
      return false;
    for (int i = n < p->nparams ? n : p->nparams; i < p->nlocals; i++) argv[i] = Value();
    sp = argv + p->nlocals;
    Frame* nf = ++fp;
    nf->fn = fn;
    nf->code = p;
    nf->pc = p->code.data();
    nf->base = argv;
    // an arrow function's `this` and new.target are the enclosing function's
    nf->thisv = arrow ? fn->bound_this : p->strict || argv[-1].t == T_OBJ ? argv[-1] : ov(global);
    nf->new_target = arrow && !fn->bound_args.empty() ? fn->bound_args[0] : Value();
    nf->rk = R_NORMAL;
    nf->construct = nf->entry = false;
    nf->aux = 0;
    nf->gen = nullptr;
    return true;
  }
  // RV, what the constructor call F returns, becomes the call's result: `this` when it is not an object (false: it threw).
  bool construct_result(Frame* f, Value& rv);
  bool run();
  // Continues a generator (MODE 0: next(V), 1: throw(V), 2: return(V)): its frame is pushed, or the result delivered.
  bool resume_gen(GenObj* g, int mode, Value v, RetKind rk, int aux);
  // The same on the C stack, until the frame suspends or ends: OUT is the yielded, awaited or returned value.
  bool resume_nested(GenObj* g, int mode, Value v, Value& out);
  bool async_step(GenObj* co, int mode, Value v);
  bool agen_step(GenObj* g, int mode, Value v);
  bool agen_drain(GenObj* g);
  bool await_then(Value v, GenObj* co, NativeFn continuation);
  void run_jobs();
  bool settle_waiter(std::size_t i, const char* how);
  RegexObj* new_regex(Object* proto);
  // A regular expression literal's value (false with the SyntaxError pending).
  bool regex_literal(Str* pattern, Str* flags, RegexProg*& known, Value& out);
  Value iter_result(Value v, bool done);
  // ORDINARY skips a Symbol.hasInstance method (it is what the default one runs).
  bool instance_of(Value v, Value ctor, bool& out, bool ordinary = false);

  // ---- nfcast_js_lib.cpp ----
  void init_lib();
  bool json_stringify(Value v, Value indent, Value& out);
  bool json_parse(Str* text, Value& out);
};

// Function.prototype.call and apply: do_call recognizes them and calls their target in place.
NRes fn_call(State& S, const CallArgs& a, void*);
NRes fn_apply(State& S, const CallArgs& a, void*);
// A generator's next / throw / return (data: the mode): do_call resumes the generator's frame in place.
bool is_constructor(StateImpl& I, Value v);
NRes gen_resume(State& S, const CallArgs& a, void* data);

// nfcast_js_more.cpp: Reflect, the symbol registry and well-known symbols, the URI functions.
void init_lib_more(StateImpl& I);
// Defines K on O from a property descriptor object. A change the object refuses throws a TypeError, or with REJECTED
// given sets it and returns true.
bool define_from_desc(StateImpl& I, Object* o, const Key& k, Value desc, bool* rejected);
bool own_descriptor(StateImpl& I, Object* o, const Key& k, Value& out);
// nfcast_js_date.cpp: Date.
void init_lib_date(StateImpl& I);
void init_lib_proxy(StateImpl& I);
void init_lib_bigint(StateImpl& I);
void init_lib_temporal(StateImpl& I);
void init_lib_calendar(StateImpl& I);
// Time zones (nfcast_js_tz.cpp). Times are in seconds since the epoch, offsets in seconds east of UTC.
std::string tz_name(const std::string& name);  // as the database spells it; empty: there is no such zone
std::string tz_primary(const std::string& name);  // what NAME (a tz_name) is another name of, else NAME
std::string tz_local();
std::int64_t tz_local_offset(std::int64_t t);
std::string tz_local_label(std::int64_t t);  // what to call the local time at T, empty if there is nothing
std::int64_t tz_offset(const std::string& name, std::int64_t t);
bool tz_transition(const std::string& name, std::int64_t t, bool next, std::int64_t& out);  // the nearest change of offset after or before T
void init_lib_module(StateImpl& I);
// nfcast_js_unicode.cpp: the data of \p{...}, present when built with naraku's tables.
bool unicode_tables();
bool unicode_property(const std::string& name, std::vector<std::pair<std::uint32_t, std::uint32_t>>& out);
bool unicode_string_property(const std::string& name, std::vector<std::u32string>& out);
bool unicode_id(std::uint32_t c, bool start);
std::uint32_t regex_canon(std::uint32_t c, bool unicode);
const std::vector<std::pair<std::uint32_t, std::uint32_t>>& regex_case_pairs(bool unicode);
std::u16string string_to_case(std::u16string_view s, bool upper);
bool unicode_normalize(std::u16string_view s, bool compat, bool composed, std::u16string& out);
// nfcast_js_regex.cpp: RegExp (after the generics object exists).
void init_lib_regex(StateImpl& I);
// nfcast_js_text.cpp: String, Number, Boolean, Symbol, Math and JSON.
void init_lib_text(StateImpl& I);
// The prototype of what a constructor native makes: `new.target.prototype` when it is an object (a subclass), else DFLT.
Object* proto_for(StateImpl& I, const CallArgs& a, Object* dflt);
// Binds a constructor native and its prototype object to each other and to the global NAME.
Function* def_ctor(StateImpl& I, const char* name, NativeFn fn, int length, Object* proto);

std::string utf16_to_utf8(std::u16string_view s);
std::u16string utf8_to_utf16(std::string_view s);
// The digits of an integer below 1e15 in absolute value, at the end of buf; empty for another number.
std::u16string_view int_digits(double d, char16_t (&buf)[24]);
bool append_int(std::u16string& out, double d);  // D appended to OUT when it is an integer whose digits are its text
std::uint64_t hash_value(Value v);  // for Map / Set keys (SameValueZero)
const char* op_name(int op);
// How an instruction moves the value stack: FALL to the next one, JUMP to its target `a` when it JUMPS.
void op_effect(const Ins& in, int& fall, int& jump, bool& jumps, bool& terminal);
// Called with every function when it is compiled, before its instructions are fused (the lowering tool's hook).
extern void (*compile_observer)(StateImpl& I, FuncProto* p);
bool aot_attach(FuncProto* p);  // nfcast_js_aot.cpp: true when a registered table has it

// ToInt32 of a number: the value itself when it is in range, else modulo 2^32 (NaN and the infinities give 0).
std::int32_t num_to_int32_slow(double d);
inline std::int32_t num_to_int32(double d) {
  if (d >= -2147483648.0 && d <= 2147483647.0) return static_cast<std::int32_t>(d);
  return num_to_int32_slow(d);
}

#if defined(__GNUC__)
__attribute__((always_inline))
#endif
inline bool is_index_num(double d, std::uint32_t& i) {
  if (d >= 0 && d < 4294967295.0) {
    i = static_cast<std::uint32_t>(d);
    return static_cast<double>(i) == d;
  }
  return false;
}

}  // namespace js
}  // namespace nfcast
