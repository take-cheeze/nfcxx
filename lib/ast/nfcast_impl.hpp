// nfcast internals shared by the translation units (nfcast_core.cpp, nfcast_ops.cpp, nfcast_parse.cpp, nfcast_nodes.cpp,
// nfcast_lib.cpp). Not for users of the library.
#pragma once
#include <cmath>
#include <memory>
#include <utility>

#include "nfcast.hpp"
#include "nfcast_tier.hpp"
#include "nfcast_tier_rt.h"

namespace nfcast {

// Metamethod events. The first group is cached as "absent" in Table::absent; the arithmetic group is ordered like the AR_*
// operators below (TM_ADD + (op - AR_ADD)).
enum TM {
  TM_INDEX,
  TM_NEWINDEX,
  TM_EQ,
  TM_LEN,
  TM_CALL,
  TM_LT,
  TM_LE,
  TM_CONCAT,
  TM_UNM,
  TM_BNOT,
  TM_ADD,
  TM_SUB,
  TM_MUL,
  TM_MOD,
  TM_POW,
  TM_DIV,
  TM_IDIV,
  TM_BAND,
  TM_BOR,
  TM_BXOR,
  TM_SHL,
  TM_SHR,
  TM_TOSTRING,
  TM_NAME,
  TM_METATABLE,
  TM_PAIRS,
  TM_SAR,  // `a ~>> b`, the arithmetic shift of the LuaJIT 3.0 syntax (docs/notes/luajit.md); not in the arithmetic group
  TM_N
};

// AR_SAR (`a ~>> b`, LuaJIT 3.0's arithmetic shift right, docs/notes/luajit.md) comes last: its event is TM_SAR, outside the group.
enum Arith { AR_ADD, AR_SUB, AR_MUL, AR_MOD, AR_POW, AR_DIV, AR_IDIV, AR_BAND, AR_BOR, AR_BXOR, AR_SHL, AR_SHR, AR_UNM, AR_BNOT, AR_SAR };

// C_CONTINUE (the `continue` statement, docs/notes/luajit.md) ends the body of the innermost loop: a loop treats it as the end
// of an iteration, which is what every loop does with a code that is neither C_BREAK nor C_RETURN.
enum Ctl { C_NORMAL = 0, C_BREAK = 1, C_RETURN = 2, C_CONTINUE = 3 };

// Unary operators besides AR_UNM and AR_BNOT, and the comparison operators.
enum { OPX_NOT = 100, OPX_LEN = 101 };
enum Cmp { CMP_EQ, CMP_NE, CMP_LT, CMP_LE, CMP_GT, CMP_GE };

struct Node;
struct VarInfo;

// A function's static description: its AST and the way it captures variables. Shared by every closure made from it; the
// nodes rewrite themselves in it, so every closure sees the specialization.
struct UpvalDesc {
  bool from_local;  // a local of the enclosing function (its Cell), else an upvalue of the enclosing function
  std::uint32_t index;
  std::string name;
  bool is_const = false;  // declared <const> (an assignment is a compile-time error)
  bool int_zero = false;  // VarInfo::int_zero of the local it names
};

struct BcBody;  // the body of a function decoded from a Lua 5.4 binary chunk (nfcast_bytecode.cpp)

struct Proto {
  int refs = 1;
  std::uint64_t uid;  // never reused, unlike the address: an inlined call site is guarded by it (nfcast_inline.inc)
  std::string chunk;  // "snippet"
  std::string name;   // for tracebacks: "function 'twice'", "main chunk", "function <snippet:3>"
  int linedefined = 0;
  int nparams = 0;
  bool vararg = false;
  int nslots = 0;  // parameters and locals
  std::vector<UpvalDesc> upvals;
  std::vector<int> captured_params;  // parameter slots that are boxed in a Cell on entry
  Node* body = nullptr;
  std::vector<std::unique_ptr<Node>> arena;  // every node of this function, including the ones that were rewritten away
  std::vector<Node*> patchables;             // nodes to patch() when the function is complete (captured locals)
  std::vector<String*> consts;               // the strings the nodes refer to, marked by the collector
  std::vector<Value> kvals;                  // other collectable constants (State::bind_globals), marked by the collector
  std::size_t inline_nodes = 0;              // nodes of inlined bodies that were cloned into this function (nfcast_inline.inc)
  std::vector<Proto*> children;
  std::uint32_t mark_epoch = 0;
  TierProto* tier = nullptr;  // the tier's counters and compiled versions of this function (nfcast_tier.cpp); null until it is called
  BcBody* bc = nullptr;       // set when the function came from a binary chunk: its body is a register machine, not nodes

  Proto();
  ~Proto();
  Proto(const Proto&) = delete;
  Proto& operator=(const Proto&) = delete;
  void retain() { ++refs; }
  void release() {
    if (--refs == 0) delete this;
  }
  template <class T, class... A>
  T* make(A&&... a) {
    T* n = new T(static_cast<A&&>(a)...);
    arena.emplace_back(static_cast<Node*>(n));  // (as a Node*: one instance of the vector's code for all the node classes)
    return n;
  }
};

// A running Lua function.
struct Frame {
  State* S;
  Closure* cl;
  Value* base;  // the parameters and locals
  Value* va;    // the extra arguments of a vararg function
  int nva;
  Rets* rets;   // where `return` puts its values
  Frame* prev;
  bool native_below;  // a native function (pcall, say) sits between this frame and PREV
  bool inlined = false;  // the body of a small function run by an inlined call node: no call_closure behind it (nfcast_inline.inc)
  int line;     // the line the function is at, for error messages and tracebacks
  Closure* tail_cl = nullptr;  // set by `return f(...)` when f is a script function: call_closure runs it in this frame (proper tail call)
  int tail_n = 0;              // its number of arguments, which `return` has moved to base[0..tail_n)
  bool tailed = false;         // this frame was entered by a tail call: a traceback says "(...tail calls...)"
};

// The function whose arena the node running in F belongs to: the nearest frame that is not an inlined body. A body inlined into
// a function is a clone owned by that function, so the nodes it creates when they rewrite themselves belong to it as well.
inline Proto* owner_proto(Frame& f) {
  Frame* r = &f;
  while (r->inlined) r = r->prev;
  return r->cl->proto;
}

// The counts of a count build (NFCAST_COUNT_NODES), per source line: the counter of line LINE of P's chunk and function, which
// lives for the rest of the process. NFCAST_COUNT_LINES=FILE writes them at exit (nfcast_core.cpp). N is the node evaluations or
// instructions; LB and SB the bytes read from and written to tables, strings and buffers.
#ifdef NFCAST_COUNT_NODES
struct LineCount {
  std::uint64_t n = 0, lb = 0, sb = 0;
  std::uint64_t mi = 0;  // machine instructions of the JIT's loops, in a merged run (jit::count::merged)
  std::uint64_t ci = 0;  // passes of the C tier's compiled code: iterations of a loop, entries of a function (line_counts_tier)
};
// Whether the C tier's compiled code takes part in the line counts (NFCAST_COUNT_LINES with NFCAST_TIER_COUNT=1, nfcast_tier.cpp).
bool line_counts_tier();
// Set when a merged run has loops to add: called once, before the counts are written.
extern void (*line_counts_extra)();
LineCount* line_count_slot(const Proto& P, int line);
LineCount* line_count_slot(const std::string& file, const std::string& function, int line);  // the SQL machine's (nfcast_sqlvm.cpp)
extern thread_local LineCount* count_at;  // the line now running, which a built-in's bytes are charged to
inline void count_bytes(std::uint64_t load, std::uint64_t store) {
  if (count_at) {
    count_at->lb += load;
    count_at->sb += store;
  }
}
// Around what runs other lines and comes back (a call, an inlined body): the bytes after it are the caller's again.
struct CountScope {
  LineCount* saved = count_at;
  CountScope() {}
  CountScope(const CountScope&) = delete;
  ~CountScope() { count_at = saved; }
};
#else
inline void count_bytes(std::uint64_t, std::uint64_t) {}
struct CountScope {
  CountScope() {}
};
#endif

struct Node {
  int line = 0;
#ifdef NFCAST_COUNT_NODES
  LineCount* count = nullptr;  // the counter of this node's line, looked up when the node first runs
#endif
  Node** slot = nullptr;  // where the parent holds this node; a rewrite stores the replacement there
  bool tail = false;      // a call that is the whole of a `return`: a tail call (set by ReturnNode; a rewrite keeps it)
  bool compound = false;  // the operator of a compound assignment (`a += b`): its metamethod gets a third argument, true (a rewrite keeps it)
  // `x - 0` with an integer constant zero, which Lua's compiler codes as `x + 0` (OP_ADDI with the constant negated; the event of
  // its metamethod stays __sub). The node's operator is AR_ADD, so a float -0.0 gives 0.0 as in Lua, in the interpreter and in
  // every tier; only the generic path looks at this, for an operand that is not a number (a rewrite keeps it).
  bool sub_zero = false;
  virtual ~Node() {}
  virtual Value eval(Frame& f) = 0;                                   // an expression's value (the first, if it has several)
  virtual void evalMulti(Frame& f, Rets& out) { out.push(eval(f)); }  // all its values (a call, `...`)
  virtual int exec(Frame& f) {                                        // a statement
    eval(f);
    return C_NORMAL;
  }
  virtual bool is_multi() const { return false; }
  virtual bool is_simple() const { return false; }  // evaluating it runs no script code and allocates nothing collectable
  virtual int node_kind() const { return 0; }       // 1 constant, 2 field access, 3 indexing (for the assignment factory)
  virtual void describe(std::string&) const {}  // "local 'x'" for "attempt to index a nil value (local 'x')"
  virtual void patch() {}                       // called once the enclosing function is complete
  // What the parser needs to know about an expression it has built.
  virtual int target_kind() const { return 0; }          // assignable: 1 local, 2 upvalue, 3 global, 4 indexed
  virtual VarInfo* target_var() const { return nullptr; }  // kind 1: the variable
  virtual int upval_index() const { return -1; }           // kind 2: the upvalue
  virtual bool is_call() const { return false; }
  virtual bool const_number(Value*) const { return false; }
  // How Lua's compiler classifies the expression (its debug information depends on it): 1 a constant that is true, 2 nil or
  // false, 0 anything else. `a and b` and `a or b` have the kind of b.
  virtual int expkind() const { return 0; }
  virtual bool concat_parts(std::vector<Node*>*) { return false; }  // a concatenation hands over its operands
  void adopt(Node*& child) {
    if (child) child->slot = &child;
  }
  // Replace this node by NEU in its parent. The node keeps running to the end of the current evaluation.
  void rewire(Node* neu) {
    neu->line = line;
    neu->slot = slot;
    neu->tail = tail;
    neu->compound = compound;
    neu->sub_zero = sub_zero;
    if (slot) *slot = neu;
  }
};

// One node evaluation: the first thing the eval, evalMulti or exec of a node does. It counts into State::stats.node_evals and
// the node's line. Compiled in only when NFCAST_COUNT_NODES is defined (a count build, tests/ast/run.sh): the default build has
// no check and no increment.
#ifdef NFCAST_COUNT_NODES
// (A node is in one function's arena and runs only in that function, so the counter it finds first stays right.) The lookup is
// out of line: inlined, its call costs every eval method a stack frame.
__attribute__((noinline, cold)) inline void count_first(Frame& f, Node& n) { n.count = line_count_slot(*f.cl->proto, n.line); }
inline void count_node(Frame& f, Node& n) {
  ++f.S->stats.node_evals;
  if (__builtin_expect(!n.count, 0)) count_first(f, n);
  ++n.count->n;
  count_at = n.count;
}
// Bytes of a node's own access, after count_node(f, n): charged to the node's line, whatever ran in between.
inline void count_bytes_at(Node& n, std::uint64_t load, std::uint64_t store) {
  if (n.count) {
    n.count->lb += load;
    n.count->sb += store;
    count_at = n.count;
  }
}
#else
inline void count_node(Frame&, Node&) {}
inline void count_bytes_at(Node&, std::uint64_t, std::uint64_t) {}
#endif

// The value a call returns while the machine-code tier finishes the statement it was in (nfcast_jit.cpp, "The calls"): set on the call
// node for the duration of the replay, and only in frame F.
struct CallReplay {
  Frame* f;
  Value v;
};
// The machine-code tier's calls (nfcast_nodes.cpp). JIT_CALL_VALUE calls the function of the call node CALL with the N arguments given,
// as the node does (the function is evaluated first, the arguments are the values, the line of the call is set), and returns its first
// value. JIT_CURRENT is the node that stands now where N stands (a respecialization replaces a node in its parent). JIT_SET_REPLAY
// makes the call node CALL return the value of R while R is set, in R's frame (null to clear it).
Value jit_call_value(Frame& f, Node* call, const Value* args, int n);
Node* jit_current(Node* n);
void jit_set_replay(Node* call, CallReplay* r);

// A local variable at parse time; nodes copy `captured` when the function is complete.
struct VarInfo {
  std::string name;
  int slot = 0;
  bool captured = false;
  bool is_const = false;
  bool kw_const = false;  // declared by LuaJIT 3.0's `const x = ...`: no local of the same name may be declared while it is visible
  bool int_zero = false;  // a compile-time constant of Lua's compiler whose value is the integer 0 (for Node::sub_zero)
};

// ---- helpers shared by the translation units --------------------------------------------------------------------------
bool raw_equal(const Value& a, const Value& b);
std::uint32_t hash_value(const Value& v);
inline bool is_long_string(const String* s) { return !s->interned; }
bool str_equal(const String* a, const String* b);

Closure* new_closure(State& S, Proto* p, std::uint32_t nup);
Cell* new_cell(State& S, const Value& v);
// Whether a safe point would collect now. The JIT's code asks after each of its allocations, and leaves at the next loop edge to
// run the safe point when it would (nfcast_jit.cpp, "Safe points").
inline bool safepoint_due(const State& S) {
  return S.bytes > S.gc_threshold || S.gc_stress || (S.memory_limit && S.bytes > S.memory_limit);
}
inline void safepoint(State& S) {
  if (safepoint_due(S)) {
    S.collect();
    if (S.memory_limit && S.bytes > S.memory_limit) S.out_of_memory();
  }
}
// The end of a loop iteration: a safe point, and a count for the tier.
inline void loop_edge(Frame& f) {
  safepoint(*f.S);
  if (f.S->tier) tier_backedge(f);
}

// Metatables and metamethods.
Table* get_metatable(State& S, const Value& v);
Value tm_value(State& S, const Value& v, TM ev);
Value tm_of_table(State& S, Table* t, TM ev);  // the metamethod of a table's metatable, nil if none (uses the absent cache)
const char* tm_name(TM ev);
String* tm_string(State& S, TM ev);

// Generic operations with metamethods. WHERE names the operand's variable in error messages; it may be null.
Value index_slow(State& S, const Value& obj, const Value& key, Node* where);
void setindex_slow(State& S, const Value& obj, const Value& key, const Value& val, Node* where);
Value arith_slow(State& S, int op, const Value& a, const Value& b, Node* na, Node* nb, bool compound = false);
bool equals_slow(State& S, const Value& a, const Value& b);
bool less_slow(State& S, const Value& a, const Value& b);   // a < b
bool lesseq_slow(State& S, const Value& a, const Value& b);  // a <= b
Value len_slow(State& S, const Value& v, Node* where);
Value concat_slow(State& S, Value* vals, int n, Node** nodes, bool compound = false);  // vals are on the stack
// Calls FN, which sits at ARGS[-1] (rooted); ARGS[0..n) are the arguments. Throws Thrown.
void call_value(State& S, const Value& fn, Value* args, int n, Rets& out, Node* where);
void call_closure(State& S, Closure* cl, Value* args, int n, Rets& out, bool from_native = false);

// Constant folding as Lua's compiler does it: false when the operation is not folded (a division by zero, a float that is
// not an integer used as one, a result that is NaN or a float zero).
bool fold_arith(int op, const Value& a, const Value& b, Value* out);
bool to_number(const Value& v, Value* out);               // a number or a string that reads as one
bool to_integer(const Value& v, std::int64_t* out);        // an integer, a float or string with an exact integer value
std::string var_info(Node* n);                             // " (local 'x')" or ""

// Lua's integer and float operators. The arithmetic is in nfcast_tier_rt.h, which the code generated by the tier shares; only the
// errors are raised here.
inline std::int64_t int_floordiv(State& S, std::int64_t a, std::int64_t b) {
  if (b == 0) S.rt_error("attempt to divide by zero");
  return nfcr_idiv(a, b);
}
inline std::int64_t int_mod(State& S, std::int64_t a, std::int64_t b) {
  if (b == 0) S.rt_error("attempt to perform 'n%0'");
  return nfcr_imod(a, b);
}
inline double flt_mod(double a, double b) { return nfcr_fmod(a, b); }
inline double flt_pow(double a, double b) { return nfcr_fpow(a, b); }
inline std::int64_t shift_left(std::int64_t x, std::int64_t y) { return nfcr_shl(x, y); }
// `x ~>> y`: the arithmetic shift right. A count of 64 or more fills with the sign; a negative count shifts left, as `>>` does.
inline std::int64_t shift_arith(std::int64_t x, std::int64_t y) { return nfcr_sar(x, y); }

// ---- the parser and the standard library --------------------------------------------------------------------------------
void open_base(State& S);
void open_string(State& S);
void open_table(State& S);
void open_math(State& S);
void register_function(State& S, Table* t, const char* prefix, const char* name, NativeFn fn);

// Node factories (nfcast_nodes.cpp). Each allocates in P's arena and adopts its children.
struct TableItem {
  Node* key;  // null: a positional item
  Node* val;
};
Node* n_const(Proto& P, int line, const Value& v);
Node* n_local(Proto& P, int line, VarInfo* vi);
Node* n_upval(Proto& P, int line, int idx, String* name);
Node* n_global(Proto& P, int line, String* name);
Node* n_index(Proto& P, int line, Node* obj, Node* key);
Node* n_call(Proto& P, int line, Node* fn, std::vector<Node*> args);
Node* n_method(Proto& P, int line, Node* obj, String* name, std::vector<Node*> args);
Node* n_function(Proto& P, int line, Proto* child);
Node* n_vararg(Proto& P, int line);
Node* n_table(Proto& P, int line, std::vector<TableItem> items);
Node* n_arith(Proto& P, int line, int op, Node* a, Node* b);
Node* n_unary(Proto& P, int line, int op, Node* a);  // op: AR_UNM, AR_BNOT, OPX_NOT, OPX_LEN
Node* n_compare(Proto& P, int line, int op, Node* a, Node* b);  // op: Cmp
Node* n_and(Proto& P, int line, Node* a, Node* b);
Node* n_or(Proto& P, int line, Node* a, Node* b);
Node* n_concat(Proto& P, int line, std::vector<Node*> parts);
Node* n_paren(Proto& P, int line, Node* e);

Node* n_block(Proto& P, int line, std::vector<Node*> stmts);
Node* n_localdecl(Proto& P, int line, std::vector<VarInfo*> vars, std::vector<Node*> exprs);
Node* n_assign(Proto& P, int line, std::vector<Node*> targets, std::vector<Node*> exprs);
Node* n_callstat(Proto& P, int line, Node* call);
Node* n_while(Proto& P, int line, Node* cond, Node* body);
Node* n_repeat(Proto& P, int line, Node* body, Node* cond);
Node* n_if(Proto& P, int line, std::vector<Node*> conds, std::vector<Node*> blocks, Node* els);
Node* n_fornum(Proto& P, int line, VarInfo* var, Node* start, Node* limit, Node* step, Node* body);
Node* n_forin(Proto& P, int line, std::vector<VarInfo*> vars, std::vector<Node*> exprs, int hidden_slot, Node* body);
Node* n_localfunc(Proto& P, int line, VarInfo* var, Node* fn);
Node* n_return(Proto& P, int line, std::vector<Node*> exprs);
Node* n_break(Proto& P, int line);
// The LuaJIT 3.0 syntax (docs/notes/luajit.md).
Node* n_continue(Proto& P, int line);
Node* n_cond(Proto& P, int line, Node* c, Node* a, Node* b, bool multi);  // c ? a : b
Node* n_coalesce(Proto& P, int line, Node* a, Node* b);                   // a ?? b
Node* n_bind(Proto& P, int line, int slot, Node* e, bool check);          // base[slot] = e; true, or whether it is not nil
Node* n_temp(Proto& P, int line, int slot, const std::string& desc);      // base[slot], named DESC in errors ("field 'x'")
// For the parser's compound assignment: a fresh node reading what N reads when N is a constant, a temp or a local (and, with VARS,
// an upvalue or a global), else null; and the object and the key (or the field name) of an indexed node.
Node* n_reread(Proto& P, Node* n, bool vars);
void n_split_indexed(Node* n, Node** obj, Node** key, String** name);
// Replaces READ, an index of a named vararg's table (`name[k]`, `name.n`) by a read of the frame's varargs; false when it cannot.
bool n_va_read(Proto& P, Node* read, const std::string& var);
// The math library functions the tiers compile as operations instead of calls (docs/notes/ast.md, "Native calls"): what the native
// value V is, or MO_NONE (nfcast_lib.cpp). None of them has an effect, reads anything but its arguments, or fails on numbers but
// for math.fmod of two integers with a zero divisor, so compiled code may run them without the record a native call needs.
enum MathOp {
  MO_NONE = 0, MO_SQRT = 1, MO_ABS = 2, MO_FLOOR, MO_CEIL, MO_MIN, MO_MAX, MO_FMOD, MO_SIN, MO_COS, MO_TAN, MO_ASIN, MO_ACOS, MO_ATAN,
  MO_EXP, MO_LOG, MO_TOINTEGER, MO_ULT
};
int native_math_op(const Value& v);
const char* math_op_name(int op);  // "floor", ...
String* n_global_name(Node* n);  // the name of a global read, else null
// The global at the root of an assignment target (`g`, `g.a.b`, `g[k]`), else null.
String* n_target_root(Node* n);
// Replaces READ (State::bind_globals) by the constant V, which P's collector marks.
void n_bind_const(Proto& P, Node* read, const Value& v);
Node* n_vararg_pack(Proto& P, int line);                                  // {n = select('#', ...), ...}

// A call of a native with a tier signature while the interpreter redoes the call that a compiled run was abandoned in: the native
// ran once already, in that run, and what it returned (or raised) is given again instead (nfcast_tier.cpp, docs/notes/ast.md,
// "Native calls"). False when there is nothing to replay.
bool tier_replay(State& S, Native* nat, Rets& out);

// Runs a native function. WHERE is the node that called it (null: another native called it).
inline void invoke_native(State& S, Native* nat, Value* args, int n, Rets& out, Node* where) {
  if (S.depth >= S.max_depth) S.rt_error("stack overflow");
  if (nat->tier_sig && S.tier && tier_replay(S, nat, out)) return;
  ++S.depth;
  Node* sw = S.call_where;
  Native* sn = S.cur_native;
  bool snf = S.nfn;
  S.call_where = where;
  S.cur_native = nat;
  S.nfn = where == nullptr;
  Args a;
  a.v = args;
  a.n = n;
  nat->fn(S, a, out, *nat);
  S.call_where = sw;
  S.cur_native = sn;
  S.nfn = snf;
  --S.depth;
}

// Parses CODE into a main-chunk Proto (retained once); null with ERR set on a syntax error.
Proto* parse_chunk(State& S, std::string_view code, const std::string& chunkname, std::string* err);
// A Lua 5.4 binary chunk (string.dump, luac) as a closure whose first upvalue is _ENV (nfcast_bytecode.cpp); null with ERR set
// on a bad chunk or on an opcode outside the subset (State::load calls it for a chunk that starts with "\x1bLua").
Closure* load_binary(State& S, std::string_view code, const std::string& chunkname, std::string* err);

}  // namespace nfcast
