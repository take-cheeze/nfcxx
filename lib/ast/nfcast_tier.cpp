// nfcast tier: hot numeric kernels become native code (docs/notes/ast.md, "Tiering").
//
// A script function that is called (or loops) often enough, and whose body is a numeric kernel, is lowered to C++, compiled by the
// nfcxx driver into a shared object and called in place of the tree. A kernel is a function whose body has only numeric and boolean
// locals and parameters, constants, arithmetic, bitwise and comparison operators, `if` / `while` / `repeat` / numeric `for` /
// `return` / `break`, reads and assignments of numeric upvalues, reads of numeric globals, and calls of other kernels through an
// upvalue or a global (itself included). Nothing else is lowered: a function that does anything more simply stays interpreted.
//
// A loop of a function that is called once (or of the main chunk, which is never a kernel) is compiled alone, as the first function of
// a unit, and taken over by compiled code in the middle of the call, at the top of an iteration (on-stack replacement): the locals the
// loop reads or assigns without declaring them go in by value and come out when it ends.
//
// Soundness. The compiled code has no side effects until it ends: it reads its arguments and the free variables it was given at entry,
// works on copies of the locals and of the upvalues it assigns (the engine writes those back when the run has ended), and returns one
// number. The one exception are its stores into tables: each is logged first, and an abandoned run is undone from the log (docs/notes/
// ast.md, "Table stores in the C tier"). So whatever it assumed and finds untrue (an argument of another type than the one it was compiled for, a
// callee that is another function now, an integer division by zero, a recursion deeper than the interpreter allows) is handled by
// abandoning the run (a longjmp to the entry) and doing the whole call again in the interpreter, which then produces the result,
// the error text and the position exactly as it would have without a tier. The arithmetic itself is the interpreter's
// (nfcast_tier_rt.h, one source for both), and the types are static: a variable has one type for the whole function (an integer, a
// float, a boolean, or a "number", which is an integer or a float as the run goes: `local s = 0` ... `s = s + 0.5`), an expression's
// type follows from its operands as in the specialized nodes, and a function in which that does not hold (a local that is a boolean
// here and a number there) is not compiled.
//
// The engine stays single threaded. There is no compile thread: a compile is a child process (the nfcxx driver) that the engine
// starts and then either waits for (sync) or polls from the calls it serves (async). The reason is that EDG's exception runtime
// keeps one global stack of try blocks (lib_src/throw.c of the front end), so a second thread running C++ code with destructors
// while the interpreter runs would corrupt it.
#include <algorithm>
#include <climits>
#include <csetjmp>
#include <csignal>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <dlfcn.h>
#include <exception>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "../eval/nfceval_build.hpp"
#include "../eval/nfceval_jit.hpp"
#include "nfcast_impl.hpp"
#include "nfcast_jit.hpp"
#include "nfcast_jitprof.hpp"

namespace nfcast {

namespace bld = nfceval::build;
namespace pjit = nfceval::jit;  // pathb-jit, as nfceval loads it (TierOptions::Jit)

namespace {

const int kMaxParams = 12;
const int kMaxLive = 24;  // live locals a loop may hand to compiled code
const std::size_t kMaxVersions = 4;
const int kMaxInstances = 48;
const unsigned kMaxRejects = 3;

// ---- count runs (docs/notes/ast.md, "Counts per line") ---------------------------------------------------------------------------
// A count build writing its line counts (NFCAST_COUNT_LINES): no tier takes work over but the ones asked to take part, the JIT with
// NFCAST_JIT_COUNT (jit::count::merged) and the C tier with NFCAST_TIER_COUNT=1 (tier_counts).
bool counting_lines() {
#ifdef NFCAST_COUNT_NODES
  static const bool on = [] {
    const char* p = std::getenv("NFCAST_COUNT_LINES");
    return p && *p;
  }();
  return on;
#else
  return false;
#endif
}

// Whether the generated code counts, so that the C tier can run in a count run. It counts at each site (ProtoIR::sites), in words
// after the unit's free variables (nfcr_Ctx::fv), which the engine zeroes at entry and adds to the line counts only when the run has
// ended (bind, commit): a run that is abandoned leaves nothing, and the interpreter that redoes it counts it. The answer never changes
// in a process, so all the code it loads counts or none does.
bool tier_counts() {
  static const bool on = [] {
    const char* p = std::getenv("NFCAST_TIER_COUNT");
    return counting_lines() && p && *p && std::strcmp(p, "0") != 0;
  }();
  return on;
}

// ---- types ---------------------------------------------------------------------------------------------------------------------
// The static types of the compiled code. Y_V: no value (a function that returns nothing). Y_Q: a value that is only good for its
// truth (`a and 5` with a boolean a): it may be a condition but not stored, passed or returned. Y_N: a number that is an integer or
// a float, which the value itself says (an nfcr_N of nfcast_tier_rt.h); a variable that gets both kinds is one, and so is what
// arithmetic makes of one and an integer.
// Y_T: a table (its Table*, as a word), in a parameter, a live local of a loop that is taken over, an upvalue or a global. The only
// things compiled code does with one are to read an element of its array part (IExpr::Index) and to pass it to another function of
// the unit; it is never assigned, returned, compared or given to a native.
enum Ty : unsigned char { Y_UNK = 0, Y_I, Y_F, Y_B, Y_V, Y_Q, Y_N, Y_T };

const char* ty_c(Ty t) {
  switch (t) {
    case Y_I: return "nfcr_i64";
    case Y_F: return "double";
    case Y_N: return "nfcr_N";
    case Y_V: return "void";
    case Y_T: return "nfcr_i64";
    default: return "int";
  }
}

char ty_ch(Ty t) {
  switch (t) {
    case Y_I: return 'i';
    case Y_F: return 'f';
    case Y_B: return 'b';
    case Y_V: return 'v';
    case Y_Q: return 'q';
    case Y_N: return 'n';
    case Y_T: return 't';
    default: return '?';
  }
}

inline bool is_num(Ty t) { return t == Y_I || t == Y_F || t == Y_N; }

// A letter of a native's tier signature (Native::tier_sig) as a type.
Ty sig_ty(char c) {
  switch (c) {
    case 'i': return Y_I;
    case 'f': return Y_F;
    case 'n': return Y_N;
    case 'b': return Y_B;
    case 'v': return Y_V;
    default: return Y_UNK;
  }
}
inline bool is_val(Ty t) { return t == Y_I || t == Y_F || t == Y_B || t == Y_N; }

Ty ty_of_tag(Tag t) {
  switch (t) {
    case T_INT: return Y_I;
    case T_FLT: return Y_F;
    case T_TRUE:
    case T_FALSE: return Y_B;
    case T_TAB: return Y_T;
    default: return Y_UNK;
  }
}

std::string sig_str(const std::vector<Ty>& sig, Ty ret) {
  std::string s;
  for (Ty t : sig) s += ty_ch(t);
  s += "->";
  s += ty_ch(ret);
  return s;
}

// The layout of the interpreter's Table and Value as compiled code reads them (IExpr::Index): the offsets of Table::arr and
// Table::asize, taken from the addresses of the fields in a probe object, and a Value of 16 bytes with its tag (a byte) first and
// its payload at 8. A build that lays them out otherwise does not lower table elements.
struct TableLayout {
  long arr, asize, meta, acap, hused;
  bool ok;
};
const TableLayout& table_layout() {
  static const TableLayout L = [] {
    alignas(Table) static unsigned char tm[sizeof(Table)];
    Table* t = reinterpret_cast<Table*>(tm);
    alignas(Value) static unsigned char vm[sizeof(Value)];
    Value* v = reinterpret_cast<Value*>(vm);
    TableLayout l;
    l.arr = static_cast<long>(reinterpret_cast<unsigned char*>(&t->arr) - tm);
    l.asize = static_cast<long>(reinterpret_cast<unsigned char*>(&t->asize) - tm);
    l.meta = static_cast<long>(reinterpret_cast<unsigned char*>(&t->meta) - tm);
    l.acap = static_cast<long>(reinterpret_cast<unsigned char*>(&t->acap) - tm);
    l.hused = static_cast<long>(reinterpret_cast<unsigned char*>(&t->hused) - tm);
    l.ok = sizeof(Value) == 16 && reinterpret_cast<unsigned char*>(&v->t) == vm && reinterpret_cast<unsigned char*>(&v->i) == vm + 8 &&
           sizeof(Tag) == 1 && sizeof(t->asize) == 4 && sizeof(unsigned) == 4 && sizeof(t->meta) == 8 && sizeof(void*) == 8 && sizeof(t->acap) == 4 &&
           sizeof(t->hused) == 4 && T_NIL == 0;
    nfcr_W one;  // (an entry of the undo log has the tag in the low byte of a word: kLogAppend)
    one.i = 1;
    unsigned char low;
    std::memcpy(&low, &one, 1);
    l.ok = l.ok && low == 1;
    return l;
  }();
  return L;
}
bool table_layout_ok() { return table_layout().ok; }

// The third word of an entry of the undo log (nfcr_Ctx::log) is the first of the old Value: its tag in the low byte. This is a nil
// with a mark above it: the store was an append that made the array part one longer and nothing else, so undoing it makes the array
// part one shorter again, and `#t` is then what it was also for a table with holes.
const long kLogAppend = 256;

// ---- the lowered form ------------------------------------------------------------------------------------------------------------
// A function as the tier sees it: expressions and statements over numbered variables (a slot of the interpreter's frame is reused
// by later declarations, a variable is not), free variables (an upvalue or a global read) and calls through a binding. It holds no
// pointers into the tree, so everything after its construction can run without the State.
struct IExpr {
  // Cond: kids = {c, a, b}; Math: op is a MathOp, kids its arguments; Coal: `a ?? b`, kids = {a, b}; Index: `t[k]`, kids = {t, k};
  // Len: `#t`, kids = {t}
  enum K { Const, Var, Free, Arith, Unary, Cmp, Eq, And, Or, Call, NCall, Cond, Math, Coal, Index, Len } k = Const;
  int id = 0;
  int line = 0;
  int op = 0;
  Ty cty = Y_UNK;  // Const
  long long ci = 0;
  double cd = 0;
  int var = -1;  // Var
  int fv = -1;   // Free
  int dep = -1;  // Call; NCall: the native (the function's NatRef)
  int site = -1;  // Free, Call: the count site of the global it reads (ProtoIR::sites); -1: it reads an upvalue or a local
  bool neg = false;  // Eq: ~=
  std::string nsig;  // NCall: the native's tier signature
  std::vector<IExpr*> kids;
};

struct IStmt {
  // Store: `t[k] = v`, exprs = {t, k, v}
  enum K { Block, Decl, Assign, If, While, Repeat, For, Return, Break, CallStat, Continue, Store } k = Block;
  int line = 0;
  std::vector<int> vars;
  std::vector<IExpr*> exprs;    // Decl, Assign: values; If: conditions; While, Repeat: the condition; For: start, limit, step; Return: 0 or 1; CallStat: the call
  std::vector<IStmt*> blocks;   // Block: statements; If: the blocks (then the else block); loops: the body
  bool has_else = false;
  bool tail = false;  // Return: `return f(...)`, a tail call (a self call of the function is a loop, see Gen::self_tail)
  int osr = 0;  // the loop at which a unit for on-stack replacement starts: 1 `while` or `repeat`, 2 an integer `for`, 3 a float `for` (no header)
  int site = -1;  // a loop: the count site of its iterations
};

// What a count run (tier_counts) counts in a function: a global read (a value or the function a call names, sizeof(Value) bytes), or a
// pass of the code (an iteration of a loop, an entry of the function). Nothing else a kernel does moves bytes (locals and upvalues are
// free). The sites are numbered as the function is lowered, so the code depends on their order and not on their lines.
struct CountSite {
  int line;
  bool pass;
};

struct FreeVar {
  // 0: upvalue INDEX of the closure, 1: global NAME; of the frame a loop is taken over in, its named vararg `...name`: 3: `name.n`,
  // 4: `name[INDEX]` (the extra arguments of a frame do not change while it runs, so they are read once, at entry)
  int kind;
  int idx;
  std::string name;
  Ty ty;     // the type of the value when the unit was built (what the entry guard checks)
  bool written = false;  // assigned by the code (upvalues only): copied in at entry, copied out when the run has ended
};

struct Dep {
  int kind;  // as FreeVar, or 2: a local of the frame the unit's loop runs in (on-stack replacement), slot IDX, in a Cell if CELL
  int idx;
  std::string name;
  int callee;  // index of the callee in the unit
  bool cell = false;
};

// A native the function calls (Native::tier_sig), through a binding as a Dep: the entry guard wants a native with the same signature.
struct NatRef {
  int kind;
  int idx;
  std::string name;
  bool cell = false;
  std::string sig;
};

// A math library function the code runs as an operation (IExpr::Math) and reaches through a binding (`local floor = math.floor`):
// the entry guard wants the binding to hold that function (native_math_op).
// KIND 3: the field FIELD of the table the global NAME holds (`math.floor`, read at every call in the interpreter).
struct MathRef {
  int kind;
  int idx;
  std::string name;
  bool cell = false;
  int op = 0;
  std::string field;
};

struct ProtoIR {
  std::uint64_t serial = 0;
  std::vector<MathRef> maths;
  bool has_math = false;  // it has an IExpr::Math: a native call in the interpreter, which the depth limit applies to
  int nparams = 0, nslots = 0, nvars = 0, line = 0;
  IStmt* body = nullptr;
  std::vector<FreeVar> fvs;
  std::vector<Dep> deps;
  std::vector<NatRef> nats;
  int nbase = 0;  // where this function's natives start in the unit's list
  std::vector<std::unique_ptr<IExpr>> exprs;
  std::vector<std::unique_ptr<IStmt>> stmts;
  int fvbase = 0;  // where this function's free variables start in the unit's array
  std::vector<CountSite> sites;
  int sbase = 0;         // where this function's count sites start in the unit's
  int entry_site = -1;   // the entries of the function (not for a loop that is taken over)
  // The function's parameters are variables PVARS[0..nparams). For a unit that starts at a loop (on-stack replacement) the first
  // function is not a function but that loop: its "parameters" are the locals of the running function that the loop reads or
  // assigns without having declared them (IN_SLOTS, their slots in the interpreter's frame), found while the loop is lowered.
  bool osr = false;
  std::vector<int> pvars, in_slots;
  std::vector<char> in_cell;     // a live local that is captured by a closure: its slot holds a Cell
  std::vector<char> in_written;  // a live local the loop assigns
};

// What the engine needs at every entry to check that the code's assumptions about the functions and variables it reads still
// hold, and to collect the values of the free variables.
struct MFree {
  int kind, idx;
  std::string name;
  Ty ty;           // the type the guard wants at entry
  bool written;
  Ty sty = Y_UNK;  // the type it is kept in while the code runs (a written variable that took both kinds of number is an N)
};
struct MDep {
  int kind, idx;
  std::string name;
  int callee;
  bool cell;
};
struct MProto {
  std::uint64_t serial;
  int nslots;
  int fvbase;
  std::vector<MFree> fvs;
  std::vector<MDep> deps;
  std::vector<NatRef> nats;
  std::vector<MathRef> maths;
  int nbase = 0;
  // TierOptions::profile: the function's site in the profile (tier_site) and the name the host gives it (name_tier_sites), since a
  // hashed site has no symbol for the runtime's dladdr: "nfcast_tier:<chunk>:<line>:<function>", or for the loop a unit starts at
  // (on-stack replacement) "nfcast_tier:<chunk>:<loop line>:loop in <function>".
  std::uint32_t site = 0;
  std::string pname;
  // A count run: the function's count sites, whose words start at SBASE, and the names its lines are counted under.
  struct Count {
    int line;
    bool pass;
    mutable struct LineCount* at;  // the line's counter, looked up when there is something to add (a line with nothing has no row)
  };
  std::vector<Count> counts;
  int sbase = 0;
  std::string chunk, fname;
};

// The site of the function numbered P in a unit, of serial SERIAL (its identity in the tier, unique to the function within a run;
// 0 for the loop of an on-stack replacement), in the profile: a 32-bit FNV-1a hash of the two. Stable within a run; a site of
// another run, or of another unit that has the same serial, is not told apart by the profile.
std::uint32_t tier_site(std::uint64_t serial, int p) {
  const std::uint64_t parts[2] = {serial, static_cast<std::uint64_t>(p)};
  std::uint32_t h = 2166136261u;
  for (std::uint64_t x : parts)
    for (int b = 0; b < 8; ++b) {
      h ^= static_cast<std::uint32_t>((x >> (8 * b)) & 0xff);
      h *= 16777619u;
    }
  return h;
}
struct UnitMeta {
  std::vector<MProto> protos;  // [0] is the function that was asked for
  int nfv = 0;
  int nsites = 0;  // the words after the free variables that count (0 unless tier_counts)
  int nnat = 0;  // natives the unit calls: a run of such a unit has buffers of its own (a native may run other compiled code)
  int max_nslots = 0;
  bool stores = false;  // the unit stores into tables: its runs have the undo log (nfcr_Ctx::log)
  bool lens = false;    // the unit takes the length of a table (store_call)
};

// ---- the state of the tier -----------------------------------------------------------------------------------------------------
typedef int (*RunFn)(nfcr_Ctx*, const nfcr_W*, nfcr_W*);

}  // namespace

struct TierState;

namespace {

struct Version {
  enum St { Building, Ready, Rejected, Failed, Dead } st = Building;
  std::vector<Ty> sig;
  Ty ret = Y_V;
  bool prof_named = false;  // TierOptions::profile: its functions' sites have been named (name_tier_sites)
  UnitMeta meta;
  std::string why;
  std::string so, tmp, cpp, log;
  bld::Child child;
  bool spawned = false;
  void* handle = nullptr;
  // The pathb-jit route (TierOptions::Jit): SO is then the unit's QBE IL (.ssa), and the code is in a pathb-jit context.
  void* qctx = nullptr;  // the context that holds the code (HANDLE is null)
  bool il = false;       // the child is writing the IL
  std::string src;       // the source while the IL is made: the shared-object route builds from it when this one gives up
  long t0 = 0;           // when the build was asked for (now_us), for the note
  // TierOptions::upgrade: the shared object of the same source, built in the background while pathb-jit's code runs. UP is that build
  // (a Version of its own for the child, the files and the handle; OWNER points back); once it is loaded, RUN is its entry point.
  // The pathb-jit context stays until the version goes: a run of its code may be on the stack when the switch is made.
  std::unique_ptr<Version> up;
  Version* owner = nullptr;
  RunFn run = nullptr;
  std::uint32_t runs = 0, aborts = 0;
  int style = 0;                // on-stack replacement: the TierLoopState::Kind of the loop (its sig is the types of the live locals)
  std::vector<int> in_slots;    //   the live locals: slots of the frame
  std::vector<char> in_cell, in_written;
  std::vector<Ty> out_ty;       //   their types when the loop has ended (a local that took both kinds of number is an N)
  TierState* T = nullptr;
  std::uint64_t mkey = 0;  // TierOptions::share: the Merkle hash of the lowered form and the types (0: not shared)
  ~Version();
};

}  // namespace

// What the tier knows about one loop (a `while`, `repeat` or numeric `for` statement) of a function: the compiled versions that take
// the loop over (on-stack replacement), and what it takes to make one.
struct TierLoop {
  std::vector<std::unique_ptr<Version>> vers;
  std::vector<int> in_slots;  // the slots of the frame the loop reads or assigns without declaring them (known once it was lowered)
  std::vector<char> in_cell, in_written;
  bool in_known = false;
  std::uint32_t edges = 0, next_try = 0;  // iterations counted since the last compile request, and how many make the next
  unsigned rejects = 0;
  bool dead = false;     // not compilable, looked at often enough
  bool blocked = false;  // a run was abandoned (or a guard failed): not again until the loop is entered anew
  bool counted = false;
  int line = 0;
  std::string reason;
  // The machine-code tier (nfcast_jit.hpp): the code, once compiled; refused (the C tier looks at the loop); blocked by a guard that
  // failed (not again until the loop is entered anew); and the iterations counted towards the compile.
  std::unique_ptr<jit::Code> jit;
  bool jit_refused = false, jit_blocked = false;
  bool jit_prof_named = false;  // TierOptions::profile: its site has been given its name (prof_bind)
  std::uint32_t jit_edges = 0;
  // The tier-up (TierOptions::jit_tierup): the machine code's count of iterations reached the threshold, so the C tier was asked for the
  // loop, and a version of it that is ready is run before the machine code is (see tier_loop).
  bool jit_tierup = false;
  // The machine code left at an operation whose result was not of the kind the code has it as (jit::Code::Site, FINISH): after four
  // of those in one entry of the loop (JIT_ENTRY_FINISHES) the loop is left to the interpreter until it is entered anew, as after a
  // guard that failed. A loop that ends that way in more than a quarter of the runs of its code (JIT_RUNS), after eight times
  // (JIT_FINISHES), is given up, as a version of the C tier that is abandoned that often is.
  std::uint32_t jit_runs = 0, jit_finishes = 0, jit_entry_finishes = 0;
};

struct TierProto {
  std::uint64_t serial = 0;
  std::vector<std::unique_ptr<TierLoop>> loops;
  std::uint32_t calls = 0, edges = 0;
  std::vector<std::unique_ptr<Version>> vers;
  std::string reason;  // why the function as a whole is not a kernel (the last time we looked)
  unsigned rejects = 0;
  std::uint32_t retry_at = 0;
  bool counted = false;
  bool dead = false;  // not a kernel, looked at often enough: the hooks return at once
  ~TierProto();
};

// What one call of a native with a tier signature (Native::tier_sig) gave a compiled run: its results, or what it raised. The values
// are pinned. A run keeps the calls it made; when it ends they are dropped, and when it is abandoned they go to the front of
// TierState::replay, where the interpreter that redoes the call finds them, in the same order, instead of running the natives again
// (docs/notes/ast.md, "Native calls").
struct TierCall {
  Native* nat = nullptr;
  int nat_pin = -1;
  std::vector<int> pins;  // the results
  int thrown_pin = -1;    // or the value of an error raised with State::error, and its traceback
  std::vector<std::string> trace;
  std::exception_ptr ex;  // or any other exception
};

struct TierState {
  TierOptions opt;
  std::deque<TierCall> replay;  // the native calls of abandoned runs that the interpreter has not reached again yet
  std::string driver, cache, rt_text, rt_dir;
  std::string prof_dir;  // TierOptions::profile: where lib/prof is (the sources of the runtime)
  std::string prof_lib;  // TierOptions::profile: the runtime as one shared object, built once (build_prof_lib)
  // TierOptions::profile with the JIT: the runtime's entry points, which the host calls around each run of a loop's machine code
  // (prof_bind). Null when the runtime could not be had; tried once.
  bool prof_tried = false;
  void (*prof_enter)(std::uint32_t) = nullptr;
  void (*prof_exit)(std::uint32_t) = nullptr;
  void (*prof_name)(std::uint32_t, const char*) = nullptr;
  bool cache_ok = false, rt_ok = false, resolved = false;
  std::uint64_t next_serial = 1;
  std::vector<Version*> pending;  // compiles running (Async)
  std::vector<Version*> queued;   // compiles waiting for one of the TierOptions::jobs to end (Async)
  unsigned tick = 0;
  unsigned build_seq = 0;
  std::map<std::uint64_t, std::string> shared;  // TierOptions::share: Merkle hash -> the shared object compiled for it
  // TierOptions::Jit: pathb-jit's entry points (null: not available, tried once), its code cache (<cache>/pathb-jit, "" for none), and
  // Path B's compiler next to the driver with the Ruby options the driver gives its helpers ("": the IL is made by the driver).
  const pjit::Api* qapi = nullptr;
  bool qapi_tried = false;
  std::string qcode, pathb_cc, pathb_rubyopt;
  bool debug = false;
  std::vector<nfcr_W> fvbuf;  // two words for each free variable of a unit: the value, and for an N its kind
  std::vector<Closure*> closbuf;
  std::vector<std::pair<Cell*, bool>> cellbuf;  // the cells a run can reach, and whether it assigns them
  std::vector<std::pair<Cell*, bool>> extrabuf; // the same for the locals a loop hands over
  // Table stores (docs/notes/ast.md, "Table stores in the C tier"): the undo log of the run that is storing (four words a store; a
  // unit that stores calls no native, so no other run starts inside it), and what its last checkpoint kept: the free variables'
  // words, the live locals and the state of the loop.
  std::vector<nfcr_W> slog;
  bool slog_busy = false;
  std::vector<nfcr_W> ckfv;
  nfcr_W ckw[2 * kMaxLive + 4];
};

namespace {

void note(TierState* T, const char* fmt, const std::string& a, const std::string& b = std::string()) {
  if (!T->debug) return;
  std::fprintf(stderr, "nfcast tier: ");
  std::fprintf(stderr, fmt, a.c_str(), b.c_str());
  std::fprintf(stderr, "\n");
}

Version::~Version() {
  if (spawned && !child.finished) {  // a compile still running: stop it and take away what it was making
    bld::abandon(child);
    ::unlink(tmp.c_str());
    ::unlink(log.c_str());
    ::unlink(cpp.c_str());
  } else if (!spawned && st == Building && !cpp.empty()) {
    ::unlink(cpp.c_str());  // queued and never started
  }
  if (T) {
    for (std::size_t i = 0; i < T->pending.size(); ++i)
      if (T->pending[i] == this) {
        T->pending.erase(T->pending.begin() + static_cast<long>(i));
        break;
      }
    for (std::size_t i = 0; i < T->queued.size(); ++i)
      if (T->queued[i] == this) {
        T->queued.erase(T->queued.begin() + static_cast<long>(i));
        break;
      }
  }
  if (handle) ::dlclose(handle);
  if (qctx) {  // as the dlclose: nothing runs the code any more. A context pathb-jit will not release stays until the process exits.
    std::string err;
    const pjit::Api* a = nullptr;
    {
      pjit::Locked l;
      a = pjit::api(std::string(), &err);  // loaded already: the context came from it
    }
    pjit::Unit u;
    u.ctx = qctx;
    if (a) pjit::release(*a, &u, &err);
  }
}

}  // namespace

TierProto::~TierProto() {}

void tier_free(TierProto* tp) { delete tp; }

namespace {

TierProto* new_tier_proto(State& S, Proto* p) {
  TierProto* tp = new TierProto();
  tp->serial = S.tier->next_serial++;
  p->tier = tp;
  return tp;
}

// ================================================================================================================================
// building the lowered form from the tree
// ================================================================================================================================
struct Fail {
  std::string why;
  bool failed() const { return !why.empty(); }
  void set(const std::string& s) {
    if (why.empty()) why = s;
  }
};

struct Unit {
  std::vector<std::unique_ptr<ProtoIR>> protos;
  std::vector<Closure*> closures;  // the closure each function was reached through (only valid while building)
  int nfv = 0;
  int nsites = 0;
  int nnat = 0;
  int max_nslots = 0;
  bool stores = false;  // a function of the unit stores into a table (IStmt::Store)
  bool lens = false;    // and one takes the length of a table (IExpr::Len)
  Node* osr_loop = nullptr;  // a unit for on-stack replacement: the loop that its first function is (the closure is the one that runs it)
  int osr_style = 0;         //   its TierLoopState::Kind
  Frame* osr_frame = nullptr;  //   the frame of the running function (while the unit is built: the locals that hold functions are read there)
};

// The first function of a unit that starts at the loop LOOP of the function of CL (on-stack replacement).
int unit_add_osr(State& S, Unit& U, Closure* cl, Node* loop, int style) {
  Proto* p = cl->proto;
  if (!p->tier) new_tier_proto(S, p);
  std::unique_ptr<ProtoIR> ir(new ProtoIR());
  ir->serial = 0;  // no function has this serial: a call of the function the loop is in is a call of a function, not of the loop
  ir->nslots = 0;  // the frame of the function the loop is in exists already; only the frames of what it calls count for the stack guard
  ir->line = p->linedefined;
  ir->osr = true;
  U.protos.push_back(std::move(ir));
  U.closures.push_back(cl);
  U.osr_loop = loop;
  U.osr_style = style;
  return 0;
}

// Adds the function of CL to the unit (or finds it); -1 with FAIL set when it cannot be one.
int unit_add(State& S, Unit& U, Closure* cl, Fail& f) {
  Proto* p = cl->proto;
  TierProto* tp = p->tier ? p->tier : new_tier_proto(S, p);
  for (std::size_t i = 0; i < U.protos.size(); ++i)
    if (U.protos[i]->serial == tp->serial) {
      if (U.closures[i] != cl) {
        f.set("one function reached through two different closures");
        return -1;
      }
      return static_cast<int>(i);
    }
  if (U.protos.size() >= 24) {
    f.set("too many functions in one unit");
    return -1;
  }
  std::unique_ptr<ProtoIR> ir(new ProtoIR());
  ir->serial = tp->serial;
  ir->nparams = p->nparams;
  ir->nslots = p->nslots;
  ir->line = p->linedefined;
  U.protos.push_back(std::move(ir));
  U.closures.push_back(cl);
  return static_cast<int>(U.protos.size()) - 1;
}

struct Builder {
  State& S;
  Unit& U;
  int pi;  // the function being built
  ProtoIR& P;
  Closure* cl;
  Fail& fail;
  std::vector<int> slot_var;

  Builder(State& s, Unit& u, int idx, Fail& f) : S(s), U(u), pi(idx), P(*u.protos[static_cast<std::size_t>(idx)]), cl(u.closures[static_cast<std::size_t>(idx)]), fail(f) {}

  IExpr* mk_expr(IExpr::K k, int line) {
    P.exprs.emplace_back(new IExpr());
    IExpr* e = P.exprs.back().get();
    e->k = k;
    e->line = line;
    e->id = static_cast<int>(P.exprs.size()) - 1;
    return e;
  }
  IStmt* mk_stmt(IStmt::K k, int line) {
    P.stmts.emplace_back(new IStmt());
    IStmt* s = P.stmts.back().get();
    s->k = k;
    s->line = line;
    return s;
  }
  int new_var() { return P.nvars++; }
  int new_site(int line, bool pass) {
    P.sites.push_back(CountSite{line, pass});
    return static_cast<int>(P.sites.size()) - 1;
  }
  int bind_slot(int slot) {
    if (slot < 0 || slot >= static_cast<int>(slot_var.size())) {
      fail.set("internal: local slot out of range");
      return -1;
    }
    int v = new_var();
    slot_var[static_cast<std::size_t>(slot)] = v;
    return v;
  }

  // The variable of the local in SLOT, as it is read or assigned. In the first function of a unit for on-stack replacement a slot
  // that nothing in the loop declared yet is a local of the running function that was declared before the loop: a live variable.
  int var_of_slot(int slot, bool cell, bool write) {
    if (slot < 0 || slot >= static_cast<int>(slot_var.size())) return -1;
    int v = slot_var[static_cast<std::size_t>(slot)];
    if (v < 0 && P.osr) {
      v = new_var();
      slot_var[static_cast<std::size_t>(slot)] = v;
      P.in_slots.push_back(slot);
      P.pvars.push_back(v);
      P.in_cell.push_back(cell);
      P.in_written.push_back(0);
    }
    if (v >= 0 && P.osr)
      for (std::size_t k = 0; k < P.pvars.size(); ++k)
        if (P.pvars[k] == v) {
          if (static_cast<bool>(P.in_cell[k]) != cell) fail.set("internal: a local that is a cell in one place and not in another");
          if (write) P.in_written[k] = 1;
        }
    if (cell && !P.osr) {
      fail.set("a local captured by a closure");
      return -1;
    }
    return v;
  }

  // The loop of a unit for on-stack replacement: its test, body and (for a `for`) loop variable, but not the header of a `for`,
  // which has run already.
  IStmt* osr_root(Node* n) {
    TierView v;
    tier_view(n, v);
    typedef TierView TV;
    switch (v.kind) {
      case TV::K_WHILE:
      case TV::K_REPEAT: {
        IStmt* s = stmt(n);
        if (s) s->osr = 1;
        return s;
      }
      case TV::K_FOR: {
        if (v.captured) return fail.set("a loop variable captured by a closure"), nullptr;
        IStmt* s = mk_stmt(IStmt::For, v.line);
        s->osr = U.osr_style == TierLoopState::FOR_INT ? 2 : 3;
        s->site = new_site(v.line, true);
        int var = bind_slot(v.slots[0]);
        if (var < 0) return nullptr;
        s->vars.push_back(var);
        IStmt* b = stmt(v.blocks[0]);
        if (!b) return nullptr;
        s->blocks.push_back(b);
        return s;
      }
      default: return fail.set("not a loop the tier takes over"), nullptr;
    }
  }

  bool build_osr() {
    Proto* p = cl->proto;
    if (!p->body) return fail.set("no body"), false;
    slot_var.assign(static_cast<std::size_t>(p->nslots) + 1, -1);
    P.body = osr_root(U.osr_loop);
    if (fail.failed() || !P.body) return false;
    P.nparams = static_cast<int>(P.pvars.size());
    if (P.nparams > kMaxLive) return fail.set("too many local variables live in the loop"), false;
    return true;
  }

  bool build() {
    Proto* p = cl->proto;
    if (P.osr) return build_osr();
    if (p->vararg) return fail.set("a vararg function"), false;
    if (!p->captured_params.empty()) return fail.set("a parameter captured by a closure"), false;
    if (p->nparams > kMaxParams) return fail.set("too many parameters"), false;
    if (!p->body) return fail.set("no body"), false;
    slot_var.assign(static_cast<std::size_t>(p->nslots > p->nparams ? p->nslots : p->nparams) + 1, -1);
    for (int k = 0; k < p->nparams; ++k) {
      slot_var[static_cast<std::size_t>(k)] = new_var();
      P.pvars.push_back(slot_var[static_cast<std::size_t>(k)]);
    }
    P.entry_site = new_site(p->linedefined, true);
    P.body = stmt(p->body);
    return !fail.failed() && P.body;
  }

  // The type of a value read from a free variable, or Y_UNK (with FAIL set).
  Ty free_ty(const Value& v, const char* what) {
    Ty t = ty_of_tag(v.t);
    if (t == Y_UNK) {
      if (v.is_closure()) fail.set(std::string("a function used as a value (") + what + ")");
      else fail.set(std::string(what) + " is not a number, a boolean or a table");
    }
    return t;
  }

  Value read_binding(int kind, int idx, const std::string& name, bool cell = false) {
    if (kind == 3 || kind == 4) {  // the named vararg of the frame the loop runs in
      Frame* fr = U.osr_frame;
      if (!fr || pi != 0) return Value();
      return kind == 3 ? Value::integer(fr->nva) : idx >= 1 && idx <= fr->nva ? fr->va[idx - 1] : Value();
    }
    if (kind == 2) {  // a local of the frame the loop runs in
      Frame* fr = U.osr_frame;
      if (!fr || idx < 0) return Value();
      const Value& sv = fr->base[idx];
      return cell ? static_cast<Cell*>(sv.o)->v : sv;
    }
    if (kind == 0) {
      if (idx < 0 || static_cast<std::uint32_t>(idx) >= cl->nup || !cl->up[idx]) return Value();
      return cl->up[idx]->v;
    }
    return S.globals->get_str(S.str(name));
  }

  int free_index(int kind, int idx, const std::string& name, Ty ty) {
    for (std::size_t i = 0; i < P.fvs.size(); ++i)
      if (P.fvs[i].kind == kind && P.fvs[i].idx == idx && P.fvs[i].name == name) return static_cast<int>(i);
    FreeVar f{kind, idx, name, ty, false};  // every member at once (a default-initialized FreeVar leaves kind, idx and ty unset)
    P.fvs.push_back(f);
    return static_cast<int>(P.fvs.size()) - 1;
  }

  // A call of a native that has a tier signature (Native::tier_sig): the code calls it through the engine (nfcr_Ctx::ncall).
  IExpr* native_call(const TierView& v, Native* nat, int kind, int idx, const std::string& name, bool cell) {
    std::string sig = nat->tier_sig;
    std::size_t gt = sig.find('>');
    bool ok = gt != std::string::npos && gt + 2 == sig.size() && std::string("ifnbv").find(sig[gt + 1]) != std::string::npos;
    for (std::size_t i = 0; ok && i < gt; ++i) ok = std::string("ifnb").find(sig[i]) != std::string::npos;
    std::string what = kind == 1 ? "'" + name + "'" : std::string("a native");
    // What a native reports (State::report_bytes) goes to the line the interpreter ran last, which depends on how its nodes have
    // specialized; and one that ends the process would take the counts of the run with it.
    if (tier_counts()) return fail.set("a call of " + what + ", a native, in a count run"), nullptr;
    if (!ok) return fail.set("a call of " + what + ", whose tier signature '" + sig + "' is not one"), nullptr;
    if (v.kids.size() - 1 != gt) return fail.set("a call of " + what + " with a different number of arguments than its tier signature has"), nullptr;
    if (gt > 12) return fail.set("a call of a native with more than 12 arguments"), nullptr;
    int ni = -1;
    for (std::size_t i = 0; i < P.nats.size(); ++i)
      if (P.nats[i].kind == kind && P.nats[i].idx == idx && P.nats[i].name == name) ni = static_cast<int>(i);
    if (ni < 0) {
      NatRef r;
      r.kind = kind;
      r.idx = idx;
      r.name = name;
      r.cell = cell;
      r.sig = sig;
      P.nats.push_back(r);
      ni = static_cast<int>(P.nats.size()) - 1;
    } else if (P.nats[static_cast<std::size_t>(ni)].sig != sig) {
      return fail.set("internal: one binding with two tier signatures"), nullptr;
    }
    IExpr* e = mk_expr(IExpr::NCall, v.line);
    e->dep = ni;
    e->nsig = sig;
    for (std::size_t i = 1; i < v.kids.size(); ++i) {
      IExpr* a = expr(v.kids[i]);
      if (!a) return nullptr;
      e->kids.push_back(a);
    }
    return e;
  }

  // A call of a math library function the tier runs as an operation (MathOp): the callee is a constant (a field bound at load,
  // State::bind_globals) or a binding that holds the function now (the entry guard checks it does at every entry). The arguments are
  // numbers (the typing checks); a last argument that is a call gives one value, as every call the tier lowers does.
  IExpr* math_call(const TierView& v, int op) {
    std::size_t n = v.kids.size() - 1;
    bool ok;
    switch (op) {
      case MO_MIN: case MO_MAX: ok = n >= 1 && n <= 12; break;
      case MO_FMOD: case MO_ULT: ok = n == 2; break;
      case MO_ATAN: ok = n == 1 || n == 2; break;
      default: ok = n == 1; break;
    }
    if (!ok) return fail.set(std::string("math.") + math_op_name(op) + " called with a number of arguments the tier does not lower"), nullptr;
    IExpr* e = mk_expr(IExpr::Math, v.line);
    e->op = op;
    for (std::size_t i = 1; i < v.kids.size(); ++i) {
      IExpr* c = expr(v.kids[i]);
      if (!c) return nullptr;
      e->kids.push_back(c);
    }
    P.has_math = true;
    return e;
  }
  IExpr* call(const TierView& v) {
    TierView fv;
    tier_view(v.kids[0], fv);
    // A library function bound at load (State::bind_globals): `math.sqrt(x)` is a constant callee, so the call is the operation.
    if (fv.kind == TierView::K_CONST && fv.k.is_native()) {
      int op = native_math_op(fv.k);
      if (!op) return fail.set("a call of a library function the tier does not lower"), nullptr;
      return math_call(v, op);
    }
    int kind, idx = -1;
    bool cell = false;
    std::string name;
    if (fv.kind == TierView::K_FIELD) {
      // `math.floor(x)` without early binding: the field of a table in a global, read by a node that has settled on tables. The
      // operation, when the field holds a math function the tier lowers; the entry guard reads the global and the field again.
      TierView ov;
      tier_view(fv.kids[0], ov);
      Value g = ov.kind == TierView::K_GLOBAL ? S.globals->get_str(ov.name) : Value();
      int op = g.t == T_TAB ? native_math_op(g.tab()->get_str(fv.name)) : 0;
      if (!op) return fail.set("a call of a field that is not a math library function the tier lowers"), nullptr;
      if (tier_counts()) return fail.set("a call of a library function read from a table, in a count run"), nullptr;
      MathRef r;
      r.kind = 3;
      r.idx = -1;
      r.name = std::string(ov.name->view());
      r.field = std::string(fv.name->view());
      r.op = op;
      bool have = false;
      for (const MathRef& o : P.maths)
        if (o.kind == 3 && o.name == r.name && o.field == r.field) have = true;
      if (!have) P.maths.push_back(r);
      return math_call(v, op);
    }
    if (fv.kind == TierView::K_UPVAL) {
      kind = 0;
      idx = fv.index;
    } else if (fv.kind == TierView::K_GLOBAL) {
      kind = 1;
      name = std::string(fv.name->view());
    } else if (fv.kind == TierView::K_LOCAL && P.osr && fv.slot >= 0 && fv.slot < static_cast<int>(slot_var.size()) &&
               slot_var[static_cast<std::size_t>(fv.slot)] < 0) {
      kind = 2;  // the loop calls a function that a local of the running function holds (not one the loop declares or assigns)
      idx = fv.slot;
      cell = fv.flag;
    } else {
      fail.set("a call of something that is not a named function");
      return nullptr;
    }
    Value cv = read_binding(kind, idx, name, cell);
    if (cv.is_native() && cv.native()->tier_sig) return native_call(v, cv.native(), kind, idx, name, cell);
    if (int op = native_math_op(cv)) {  // `local floor = math.floor`: the operation, with the binding as an entry guard
      // (a count run counts the read of a global that names the function, which the operation does not make)
      if (kind == 1 && tier_counts()) return fail.set("a call of '" + name + "', a library function in a global, in a count run"), nullptr;
      bool have = false;
      for (const MathRef& r : P.maths)
        if (r.kind == kind && r.idx == idx && r.name == name) have = true;  // (one binding holds one function while the unit is built)
      if (!have) {
        MathRef r;
        r.kind = kind;
        r.idx = idx;
        r.name = name;
        r.cell = cell;
        r.op = op;
        P.maths.push_back(r);
      }
      return math_call(v, op);
    }
    if (!cv.is_closure()) {
      fail.set("a call of '" + (kind == 1 ? name : std::string(kind == 2 ? "a local" : "an upvalue")) + "', which is not a script function now");
      return nullptr;
    }
    int callee = unit_add(S, U, cv.closure(), fail);
    if (callee < 0) return nullptr;
    int dep = -1;
    for (std::size_t i = 0; i < P.deps.size(); ++i)
      if (P.deps[i].kind == kind && P.deps[i].idx == idx && P.deps[i].name == name) dep = static_cast<int>(i);
    if (dep < 0) {
      Dep d;
      d.kind = kind;
      d.idx = idx;
      d.name = name;
      d.callee = callee;
      d.cell = cell;
      P.deps.push_back(d);
      dep = static_cast<int>(P.deps.size()) - 1;
    }
    IExpr* e = mk_expr(IExpr::Call, v.line);
    e->dep = dep;
    if (kind == 1) e->site = new_site(fv.line, false);
    for (std::size_t i = 1; i < v.kids.size(); ++i) {
      IExpr* a = expr(v.kids[i]);
      if (!a) return nullptr;
      e->kids.push_back(a);
    }
    Proto* cp = U.closures[static_cast<std::size_t>(callee)]->proto;
    if (static_cast<int>(e->kids.size()) != cp->nparams) {
      fail.set("a call with a different number of arguments than the function has parameters");
      return nullptr;
    }
    return e;
  }

  IExpr* expr(Node* n) {
    if (fail.failed()) return nullptr;
    TierView v;
    tier_view(n, v);
    typedef TierView TV;
    switch (v.kind) {
      case TV::K_CONST: {
        IExpr* e = mk_expr(IExpr::Const, v.line);
        switch (v.k.t) {
          case T_INT: e->cty = Y_I; e->ci = v.k.i; break;
          case T_FLT: e->cty = Y_F; e->cd = v.k.d; break;
          case T_TRUE: e->cty = Y_B; e->ci = 1; break;
          case T_FALSE: e->cty = Y_B; e->ci = 0; break;
          default: fail.set("a constant that is not a number or a boolean"); return nullptr;
        }
        return e;
      }
      case TV::K_LOCAL: {
        int var = var_of_slot(v.slot, v.flag, false);
        if (var < 0) return fail.set("internal: a local that is not bound"), nullptr;
        IExpr* e = mk_expr(IExpr::Var, v.line);
        e->var = var;
        return e;
      }
      case TV::K_UPVAL:
      case TV::K_GLOBAL: {
        int kind = v.kind == TV::K_UPVAL ? 0 : 1;
        int idx = v.kind == TV::K_UPVAL ? v.index : -1;
        std::string name = v.kind == TV::K_GLOBAL ? std::string(v.name->view()) : std::string();
        Value val = read_binding(kind, idx, name);
        Ty t = free_ty(val, kind == 1 ? ("global '" + name + "'").c_str() : "an upvalue");
        if (t == Y_UNK) return nullptr;
        IExpr* e = mk_expr(IExpr::Free, v.line);
        e->fv = free_index(kind, idx, name, t);
        if (kind == 1) e->site = new_site(v.line, false);
        return e;
      }
      case TV::K_ARITH: {
        IExpr* e = mk_expr(IExpr::Arith, v.line);
        e->op = v.op;
        for (Node* k : v.kids) {
          IExpr* c = expr(k);
          if (!c) return nullptr;
          e->kids.push_back(c);
        }
        return e;
      }
      case TV::K_UNARY: {
        if (v.op == OPX_LEN) {  // of a table: Table::length (docs/notes/ast.md, "Table elements in the C tier")
          // (a count run counts what the interpreter reads for it)
          if (tier_counts()) return fail.set("the length operator, in a count run"), nullptr;
          if (!table_layout_ok()) return fail.set("the length operator: the layout of a table or a value is not the one the code reads"), nullptr;
          U.lens = true;
        } else if (v.op != AR_UNM && v.op != AR_BNOT && v.op != OPX_NOT) {
          return fail.set("a unary operator the tier does not lower"), nullptr;
        }
        IExpr* e = mk_expr(v.op == OPX_LEN ? IExpr::Len : IExpr::Unary, v.line);
        e->op = v.op;
        IExpr* c = expr(v.kids[0]);
        if (!c) return nullptr;
        e->kids.push_back(c);
        return e;
      }
      case TV::K_CMP:
      case TV::K_EQ:
      case TV::K_AND:
      case TV::K_OR: {
        IExpr* e = mk_expr(v.kind == TV::K_CMP ? IExpr::Cmp : v.kind == TV::K_EQ ? IExpr::Eq : v.kind == TV::K_AND ? IExpr::And : IExpr::Or, v.line);
        e->op = v.op;
        e->neg = v.flag;
        for (Node* k : v.kids) {
          IExpr* c = expr(k);
          if (!c) return nullptr;
          e->kids.push_back(c);
        }
        return e;
      }
      case TV::K_CALL: return call(v);
      case TV::K_COND: {
        IExpr* e = mk_expr(IExpr::Cond, v.line);
        for (Node* k : v.kids) {
          IExpr* c = expr(k);
          if (!c) return nullptr;
          e->kids.push_back(c);
        }
        return e;
      }
      case TV::K_COALESCE: {  // `a ?? b`: a, unless it is nil (only a call that returns nothing is, among what a kernel computes)
        TierView lv;
        tier_view(v.kids[0], lv);
        if (lv.kind != TV::K_CALL) return expr(v.kids[0]);  // a value: b is never evaluated, and need not be something a kernel has
        IExpr* e = mk_expr(IExpr::Coal, v.line);
        for (Node* k : v.kids) {
          IExpr* c = expr(k);
          if (!c) return nullptr;
          e->kids.push_back(c);
        }
        return e;
      }
      case TV::K_INDEX: {  // `t[k]`, a read of the array part (docs/notes/ast.md, "Table elements in the C tier")
        // (a count run counts the bytes of the read on its line, which the code does not)
        if (tier_counts()) return fail.set("a table element, in a count run"), nullptr;
        if (!table_layout_ok()) return fail.set("a table element: the layout of a table or a value is not the one the code reads"), nullptr;
        IExpr* e = mk_expr(IExpr::Index, v.line);
        for (Node* k : v.kids) {
          IExpr* c = expr(k);
          if (!c) return nullptr;
          e->kids.push_back(c);
        }
        return e;
      }
      case TV::K_TEMP: {  // a hidden slot, bound by a K_BIND before it in the text
        int var = var_of_slot(v.slot, false, false);
        if (var < 0) return fail.set("internal: a hidden slot that is not bound"), nullptr;
        IExpr* e = mk_expr(IExpr::Var, v.line);
        e->var = var;
        return e;
      }
      case TV::K_BIND:  // (what follows a link is a field, an index or a call of the value: never a kernel's)
        return fail.set("a link of a safe navigation chain"), nullptr;
      case TV::K_VAINDEX: {  // `name.n` and `name[k]` of a named vararg: values of the frame, fixed while the loop runs
        if (!P.osr) return fail.set("a read of a named vararg outside a loop that is taken over"), nullptr;
        int kind = 3, idx = -1;
        if (!v.name) {
          TierView kv;
          tier_view(v.kids[0], kv);
          if (kv.kind != TV::K_CONST || kv.k.t != T_INT || kv.k.i < 1 || kv.k.i > 1000000)
            return fail.set("a read of a named vararg at a key that is not a constant"), nullptr;
          kind = 4;
          idx = static_cast<int>(kv.k.i);
        }
        Value val = read_binding(kind, idx, std::string());
        Ty t = free_ty(val, "a vararg");
        if (t == Y_UNK) return nullptr;
        IExpr* e = mk_expr(IExpr::Free, v.line);
        e->fv = free_index(kind, idx, std::string(), t);
        return e;
      }
      default: fail.set("an expression the tier does not lower"); return nullptr;
    }
  }

  IStmt* stmt(Node* n) {
    if (fail.failed()) return nullptr;
    TierView v;
    tier_view(n, v);
    typedef TierView TV;
    switch (v.kind) {
      case TV::K_BLOCK: {
        IStmt* b = mk_stmt(IStmt::Block, v.line);
        for (Node* k : v.kids) {
          IStmt* s = stmt(k);
          if (!s) return nullptr;
          b->blocks.push_back(s);
        }
        return b;
      }
      case TV::K_DECL:
      case TV::K_ASSIGN: {
        bool decl = v.kind == TV::K_DECL;
        if (decl && v.captured) return fail.set("a local captured by a closure"), nullptr;
        for (int tk : v.tkinds)
          if (tk == TV::T_OTHER) return fail.set("an assignment to a global or a field"), nullptr;
        if (v.kids.size() != v.slots.size()) return fail.set("an assignment or declaration with a different number of values and variables"), nullptr;
        IStmt* s = mk_stmt(decl ? IStmt::Decl : IStmt::Assign, v.line);
        for (Node* k : v.kids) {
          IExpr* e = expr(k);
          if (!e) return nullptr;
          s->exprs.push_back(e);
        }
        for (int slot : v.slots) {
          if (decl) {
            int var = bind_slot(slot);
            if (var < 0) return nullptr;
            s->vars.push_back(var);
          } else if (v.tkinds[s->vars.size()] == TV::T_UPVAL) {
            Value cv = read_binding(0, slot, std::string());
            Ty t = free_ty(cv, "an assigned upvalue");
            if (t == Y_UNK) return nullptr;
            int fi = free_index(0, slot, std::string(), t);
            P.fvs[static_cast<std::size_t>(fi)].written = true;
            s->vars.push_back(-1 - fi);  // an upvalue: -1 - its index among the free variables
          } else {
            int var = var_of_slot(slot, v.tkinds[s->vars.size()] == TV::T_CELL, true);
            if (var < 0) return fail.set("internal: an assignment to a local that is not bound"), nullptr;
            s->vars.push_back(var);
          }
        }
        return s;
      }
      case TV::K_IF: {
        IStmt* s = mk_stmt(IStmt::If, v.line);
        for (Node* k : v.kids) {
          IExpr* e = expr(k);
          if (!e) return nullptr;
          s->exprs.push_back(e);
        }
        for (Node* b : v.blocks) {
          IStmt* bs = stmt(b);
          if (!bs) return nullptr;
          s->blocks.push_back(bs);
        }
        if (v.els) {
          IStmt* bs = stmt(v.els);
          if (!bs) return nullptr;
          s->blocks.push_back(bs);
          s->has_else = true;
        }
        return s;
      }
      case TV::K_WHILE: {
        IStmt* s = mk_stmt(IStmt::While, v.line);
        s->site = new_site(v.line, true);
        IExpr* c = expr(v.cond);
        if (!c) return nullptr;
        s->exprs.push_back(c);
        IStmt* b = stmt(v.blocks[0]);
        if (!b) return nullptr;
        s->blocks.push_back(b);
        return s;
      }
      case TV::K_REPEAT: {
        IStmt* s = mk_stmt(IStmt::Repeat, v.line);
        s->site = new_site(v.line, true);
        IStmt* b = stmt(v.blocks[0]);  // the condition sees the body's locals: the body first
        if (!b) return nullptr;
        s->blocks.push_back(b);
        IExpr* c = expr(v.cond);
        if (!c) return nullptr;
        s->exprs.push_back(c);
        return s;
      }
      case TV::K_FOR: {
        if (v.captured) return fail.set("a loop variable captured by a closure"), nullptr;
        IStmt* s = mk_stmt(IStmt::For, v.line);
        s->site = new_site(v.line, true);
        for (std::size_t i = 0; i < 3; ++i) {
          if (!v.kids[i]) {
            if (i == 2) break;
            return fail.set("internal: a for loop without a bound"), nullptr;
          }
          IExpr* e = expr(v.kids[i]);
          if (!e) return nullptr;
          s->exprs.push_back(e);
        }
        int var = bind_slot(v.slots[0]);
        if (var < 0) return nullptr;
        s->vars.push_back(var);
        IStmt* b = stmt(v.blocks[0]);
        if (!b) return nullptr;
        s->blocks.push_back(b);
        return s;
      }
      case TV::K_RETURN: {
        if (v.kids.size() > 1) return fail.set("a return of several values"), nullptr;
        IStmt* s = mk_stmt(IStmt::Return, v.line);
        s->tail = v.tail;
        if (!v.kids.empty()) {
          IExpr* e = expr(v.kids[0]);
          if (!e) return nullptr;
          s->exprs.push_back(e);
        }
        return s;
      }
      case TV::K_BIND: {  // as a statement (the key of a compound assignment, evaluated once): a declaration of the hidden slot
        IStmt* s = mk_stmt(IStmt::Decl, v.line);
        IExpr* e = expr(v.kids[0]);
        if (!e) return nullptr;
        s->exprs.push_back(e);
        int var = bind_slot(v.slot);
        if (var < 0) return nullptr;
        s->vars.push_back(var);
        return s;
      }
      case TV::K_SETINDEX: {  // `t[k] = v`, a store at an integer key (docs/notes/ast.md, "Table stores in the C tier")
        // (a count run counts the bytes of the store on its line, which the code does not)
        if (tier_counts()) return fail.set("a table store, in a count run"), nullptr;
        if (!table_layout_ok()) return fail.set("a table store: the layout of a table or a value is not the one the code writes"), nullptr;
        IStmt* s = mk_stmt(IStmt::Store, v.line);
        for (Node* k : v.kids) {
          IExpr* e = expr(k);
          if (!e) return nullptr;
          s->exprs.push_back(e);
        }
        U.stores = true;
        return s;
      }
      case TV::K_BREAK: return mk_stmt(IStmt::Break, v.line);
      case TV::K_CONTINUE: return mk_stmt(IStmt::Continue, v.line);
      case TV::K_CALL: {
        IStmt* s = mk_stmt(IStmt::CallStat, v.line);
        IExpr* e = call(v);
        if (!e) return nullptr;
        s->exprs.push_back(e);
        return s;
      }
      default: fail.set("a statement the tier does not lower (a table, a string, a closure, a global write, ...)"); return nullptr;
    }
  }
};

// Builds the unit for the function of CL: that function and every kernel it calls.
bool build_unit(State& S, Unit& U, Closure* cl, Fail& f, Node* osr_loop = nullptr, int osr_style = 0) {
  if (osr_loop) unit_add_osr(S, U, cl, osr_loop, osr_style);
  else if (unit_add(S, U, cl, f) < 0) return false;
  for (std::size_t i = 0; i < U.protos.size(); ++i) {  // the unit grows while we go
    Builder b(S, U, static_cast<int>(i), f);
    if (!b.build()) {
      f.set("?");
      return false;
    }
  }
  int base = 0, nbase = 0, sbase = 0;
  for (std::unique_ptr<ProtoIR>& p : U.protos) {
    p->fvbase = base;
    base += static_cast<int>(p->fvs.size());
    p->nbase = nbase;
    nbase += static_cast<int>(p->nats.size());
    p->sbase = sbase;
    sbase += static_cast<int>(p->sites.size());
    if (p->nslots > U.max_nslots) U.max_nslots = p->nslots;
  }
  U.nfv = base;
  U.nsites = sbase;
  U.nnat = nbase;
  // A native may do anything, and what it did is replayed when the run is abandoned; a store is undone. The two together would need
  // the order of both kept, so such a unit is not compiled.
  if (U.stores && U.nnat) {
    f.set("a table store in code that calls a native function");
    return false;
  }
  return true;
}

// ================================================================================================================================
// Merkle hashes (docs/notes/astro.md, "lib/ast spike")
// ================================================================================================================================
// The hash of a node is the hash of its kind, its operands and the hashes of its children, as in ASTro's. What the generated code does
// not depend on is left out: lines, expression ids, and names of locals (a variable is a number). So `function(a) return a + 1 end` on
// line 3 and `function(zz) return zz + 1 end` on line 90 have one hash. Free variables and callees are numbered by first use and
// hashed with their binding (kind, index, name), so a different global is a different hash.
inline std::uint64_t mix(std::uint64_t h, std::uint64_t x) {
  h = (h ^ x) * 1099511628211ULL;
  h ^= h >> 29;
  return h * 0x9e3779b97f4a7c15ULL;
}

std::uint64_t merkle_expr(const IExpr* e, std::vector<std::uint64_t>* all) {
  std::size_t at = 0;
  if (all) {
    at = all->size();
    all->push_back(0);
  }
  std::uint64_t h = mix(0x45, static_cast<std::uint64_t>(e->k));
  h = mix(h, static_cast<std::uint64_t>(e->op));
  h = mix(h, static_cast<std::uint64_t>(e->cty));
  h = mix(h, static_cast<std::uint64_t>(e->ci));
  std::uint64_t bits;
  std::memcpy(&bits, &e->cd, sizeof bits);
  h = mix(h, bits);
  h = mix(h, static_cast<std::uint64_t>(e->var + 1));
  h = mix(h, static_cast<std::uint64_t>(e->fv + 1));
  h = mix(h, static_cast<std::uint64_t>(e->dep + 1));
  h = mix(h, e->neg ? 1 : 0);
  h = mix(h, e->kids.size());
  if (e->k == IExpr::NCall)  // the native's signature, which the code it gets depends on (its identity does not)
    for (char c : e->nsig) h = mix(h, static_cast<unsigned char>(c));
  for (const IExpr* k : e->kids) h = mix(h, merkle_expr(k, all));
  if (all) (*all)[at] = h;
  return h;
}

std::uint64_t merkle_stmt(const IStmt* s, std::vector<std::uint64_t>* all) {
  std::size_t at = 0;
  if (all) {
    at = all->size();
    all->push_back(0);
  }
  std::uint64_t h = mix(0x53, static_cast<std::uint64_t>(s->k));
  h = mix(h, s->vars.size());
  for (int v : s->vars) h = mix(h, static_cast<std::uint64_t>(v));
  h = mix(h, (s->has_else ? 1 : 0) | (s->tail ? 2 : 0) | (static_cast<std::uint64_t>(s->osr) << 2));
  h = mix(h, s->exprs.size());
  for (const IExpr* e : s->exprs) h = mix(h, merkle_expr(e, all));
  h = mix(h, s->blocks.size());
  for (const IStmt* b : s->blocks) h = mix(h, merkle_stmt(b, all));
  if (all) (*all)[at] = h;
  return h;
}

std::uint64_t mix_str(std::uint64_t h, const std::string& s) {
  for (unsigned char c : s) h = mix(h, c);
  return mix(h, s.size());
}

// The hash of a unit and the types it is compiled for: the bodies, what they read from outside, whom they call.
std::uint64_t merkle_unit(const Unit& U, const std::vector<Ty>& sig, const UnitMeta& m, Ty ret, std::vector<std::uint64_t>* all,
                          bool profile = false) {
  std::uint64_t h = mix(0x55, sig.size());
  for (Ty t : sig) h = mix(h, static_cast<std::uint64_t>(t));
  h = mix(h, static_cast<std::uint64_t>(ret));
  h = mix(h, static_cast<std::uint64_t>(m.nfv));
  h = mix(h, static_cast<std::uint64_t>(m.nnat));
  h = mix(h, static_cast<std::uint64_t>(m.max_nslots));
  if (profile) h = mix(h, 0x70726f67);  // instrumented code is a different version (plain code is hashed as it always was); linked to the shared runtime
  if (tier_counts()) h = mix(h, 0x636e7473);  // so is code that counts
  std::size_t at = 0;
  if (all) {
    at = all->size();
    all->push_back(0);
  }
  for (std::size_t i = 0; i < U.protos.size(); ++i) {
    const ProtoIR* p = U.protos[i].get();
    h = mix(h, static_cast<std::uint64_t>(p->nparams));
    h = mix(h, static_cast<std::uint64_t>(p->nslots));
    h = mix(h, static_cast<std::uint64_t>(p->nvars));
    for (int v : p->pvars) h = mix(h, static_cast<std::uint64_t>(v));
    for (const MFree& f : m.protos[i].fvs) {
      h = mix(mix(mix(h, static_cast<std::uint64_t>(f.kind)), static_cast<std::uint64_t>(f.idx)), static_cast<std::uint64_t>(f.ty));
      h = mix(mix_str(h, f.name), static_cast<std::uint64_t>(f.sty) * 4 + (f.written ? 1 : 0));
    }
    for (const MDep& d : m.protos[i].deps) {
      h = mix(mix(mix(h, static_cast<std::uint64_t>(d.kind)), static_cast<std::uint64_t>(d.idx)), static_cast<std::uint64_t>(d.callee) * 2 + (d.cell ? 1 : 0));
      h = mix_str(h, d.name);
    }
    for (const MathRef& r : m.protos[i].maths) {
      h = mix(mix(mix(h, static_cast<std::uint64_t>(r.kind)), static_cast<std::uint64_t>(r.idx)), static_cast<std::uint64_t>(r.op) * 2 + (r.cell ? 1 : 0));
      h = mix_str(mix_str(h, r.name), r.field);
    }
    h = mix(h, p->body ? merkle_stmt(p->body, all) : 0);
  }
  if (all) (*all)[at] = h;
  return h;
}

// ================================================================================================================================
// types
// ================================================================================================================================
struct Inst {
  int proto = 0;
  std::vector<Ty> sig;
  std::vector<Ty> vty;
  Ty ret = Y_UNK;
  std::vector<Ty> ety;
  std::vector<int> cinst;
  std::string bad;
};

bool has_break(const IStmt* s) {
  switch (s->k) {
    case IStmt::Break: return true;
    case IStmt::Block:
    case IStmt::If:
      for (const IStmt* b : s->blocks)
        if (has_break(b)) return true;
      return false;
    default: return false;  // a break inside a nested loop leaves that loop
  }
}

bool const_true(const IExpr* e) {
  if (e->k != IExpr::Const) return false;
  return e->cty == Y_B ? e->ci != 0 : true;
}

// Can control reach the end of S?
bool can_complete(const IStmt* s) {
  switch (s->k) {
    case IStmt::Block:
      for (const IStmt* b : s->blocks)
        if (!can_complete(b)) return false;
      return true;
    case IStmt::Return:
    case IStmt::Break:
    case IStmt::Continue: return false;
    case IStmt::If:
      if (!s->has_else) return true;
      for (const IStmt* b : s->blocks)
        if (can_complete(b)) return true;
      return false;
    case IStmt::While: return const_true(s->exprs[0]) ? has_break(s->blocks[0]) : true;
    default: return true;
  }
}

struct Infer {
  Unit& U;
  std::deque<Inst> insts;  // a deque: get_inst adds to it while a caller holds a reference to one of its elements
  bool changed = false;
  std::string error;
  std::vector<Ty> fvty;  // the type each free variable of the unit is kept in (by the unit's index: fvbase + the function's own)

  explicit Infer(Unit& u) : U(u) {
    for (const std::unique_ptr<ProtoIR>& p : u.protos) {
      if (fvty.size() < static_cast<std::size_t>(p->fvbase) + p->fvs.size()) fvty.resize(static_cast<std::size_t>(p->fvbase) + p->fvs.size(), Y_UNK);
      for (std::size_t j = 0; j < p->fvs.size(); ++j) fvty[static_cast<std::size_t>(p->fvbase) + j] = p->fvs[j].ty;
    }
  }

  ProtoIR& proto(const Inst& I) { return *U.protos[static_cast<std::size_t>(I.proto)]; }

  int get_inst(int proto_idx, const std::vector<Ty>& sig) {
    for (std::size_t i = 0; i < insts.size(); ++i)
      if (insts[i].proto == proto_idx && insts[i].sig == sig) return static_cast<int>(i);
    if (static_cast<int>(insts.size()) >= kMaxInstances) {
      error = "too many instances of functions (one per combination of argument types)";
      return -1;
    }
    Inst I;
    I.proto = proto_idx;
    I.sig = sig;
    ProtoIR& P = *U.protos[static_cast<std::size_t>(proto_idx)];
    I.vty.assign(static_cast<std::size_t>(P.nvars), Y_UNK);
    for (std::size_t k = 0; k < sig.size() && k < static_cast<std::size_t>(P.nparams); ++k) I.vty[static_cast<std::size_t>(P.pvars[k])] = sig[k];
    I.ety.assign(P.exprs.size(), Y_UNK);
    I.cinst.assign(P.exprs.size(), -1);
    insts.push_back(std::move(I));
    changed = true;
    return static_cast<int>(insts.size()) - 1;
  }

  void bad(Inst& I, const std::string& why) {
    if (I.bad.empty()) I.bad = why;
  }

  // DST (the type of a variable or of a result) takes in a value of type T. A number of one kind and a number of the other make a
  // Y_N; a boolean (or no value) with anything else is not a kernel.
  void join(Inst& I, Ty& dst, Ty t, const char* what) {
    if (t == Y_UNK) return;
    if (dst == Y_UNK) {
      dst = t;
      changed = true;
    } else if (dst != t) {
      if (is_num(dst) && is_num(t)) {
        if (dst != Y_N) {  // N takes in an integer and a float alike
          dst = Y_N;
          changed = true;
        }
      } else {
        bad(I, std::string(what) + " has two types (" + ty_ch(dst) + " and " + ty_ch(t) + ")");
      }
    }
  }

  // Need a value (an integer, a float or a boolean) here.
  bool need_val(Inst& I, Ty t, const char* what) {
    if (t == Y_UNK) return false;
    if (!is_val(t)) {
      bad(I, std::string(what) + " has no value of a storable type");
      return false;
    }
    return true;
  }

  static Ty ty(const Inst& I, const IExpr* e) { return I.ety[static_cast<std::size_t>(e->id)]; }

  Ty ex(Inst& I, IExpr* e) {
    Ty t = ex_(I, e);
    I.ety[static_cast<std::size_t>(e->id)] = t;
    return t;
  }

  Ty ex_(Inst& I, IExpr* e) {
    ProtoIR& P = proto(I);
    switch (e->k) {
      case IExpr::Const: return e->cty;
      case IExpr::Var: return I.vty[static_cast<std::size_t>(e->var)];
      case IExpr::Free: return fvty[static_cast<std::size_t>(P.fvbase + e->fv)];
      case IExpr::Arith: {
        Ty a = ex(I, e->kids[0]), b = ex(I, e->kids[1]);
        if (a == Y_UNK || b == Y_UNK) return Y_UNK;
        if (!is_num(a) || !is_num(b)) {
          bad(I, "arithmetic on a boolean");
          return Y_UNK;
        }
        switch (e->op) {
          case AR_ADD: case AR_SUB: case AR_MUL: case AR_MOD: case AR_IDIV:
            if (a == Y_F || b == Y_F) return Y_F;  // a float and anything is a float
            return a == Y_I && b == Y_I ? Y_I : Y_N;
          case AR_DIV: case AR_POW: return Y_F;
          case AR_BAND: case AR_BOR: case AR_BXOR: case AR_SHL: case AR_SHR: case AR_SAR:
            if (a != Y_F && b != Y_F) return Y_I;  // an N is converted when it runs, and abandons the run if it has no integer value
            bad(I, "a bitwise operation on a float");
            return Y_UNK;
          default: bad(I, "an arithmetic operator the tier does not lower"); return Y_UNK;
        }
      }
      case IExpr::Unary: {
        Ty a = ex(I, e->kids[0]);
        if (a == Y_UNK) return Y_UNK;
        if (e->op == OPX_NOT) {
          if (a == Y_V) {
            bad(I, "'not' of a call that returns nothing");
            return Y_UNK;
          }
          return Y_B;
        }
        if (e->op == AR_UNM) {
          if (is_num(a)) return a;
          bad(I, "unary minus on a boolean");
          return Y_UNK;
        }
        if (a == Y_I || a == Y_N) return Y_I;
        bad(I, "bitwise not on a float");
        return Y_UNK;
      }
      case IExpr::Cmp: {
        Ty a = ex(I, e->kids[0]), b = ex(I, e->kids[1]);
        if (a == Y_UNK || b == Y_UNK) return Y_UNK;
        if (!is_num(a) || !is_num(b)) {
          bad(I, "an order comparison of non-numbers");
          return Y_UNK;
        }
        return Y_B;
      }
      case IExpr::Eq: {
        Ty a = ex(I, e->kids[0]), b = ex(I, e->kids[1]);
        if (a == Y_UNK || b == Y_UNK) return Y_UNK;
        if ((is_num(a) && is_num(b)) || (a == Y_B && b == Y_B)) return Y_B;
        bad(I, "an equality comparison of a boolean with a number, or of something without a value");
        return Y_UNK;
      }
      case IExpr::And:
      case IExpr::Or: {
        Ty a = ex(I, e->kids[0]), b = ex(I, e->kids[1]);
        if (a == Y_UNK || b == Y_UNK) return Y_UNK;
        if (a == Y_V || b == Y_V) {
          bad(I, "'and' / 'or' of a call that returns nothing");
          return Y_UNK;
        }
        bool is_and = e->k == IExpr::And;
        if (is_num(a)) return is_and ? b : a;  // a number is always true
        if (a == Y_B && b == Y_B) return Y_B;
        return Y_Q;
      }
      case IExpr::Math: {
        bool known = true, all_i = true, all_f = true, any_n = false;
        for (IExpr* k : e->kids) {
          Ty t = ex(I, k);
          if (t == Y_UNK) {
            known = false;
            continue;
          }
          if (!is_num(t)) {
            bad(I, std::string("math.") + math_op_name(e->op) + " of something that is not a number");
            return Y_UNK;
          }
          all_i = all_i && t == Y_I;
          all_f = all_f && t == Y_F;
          any_n = any_n || t == Y_N;
        }
        if (!known) return Y_UNK;
        switch (e->op) {
          case MO_ABS: return ty(I, e->kids[0]);  // abs keeps the kind
          case MO_FLOOR: case MO_CEIL: case MO_TOINTEGER:
            return Y_I;  // a float with no integer value (out of range, a nan; any fraction for tointeger) abandons the run
          case MO_MIN: case MO_MAX: return all_i ? Y_I : all_f ? Y_F : Y_N;  // the result is one of the arguments, as it is
          case MO_FMOD:
            if (any_n) {
              bad(I, "math.fmod of a number that is an integer or a float only at run time");
              return Y_UNK;
            }
            return all_i ? Y_I : Y_F;
          case MO_ULT:
            if (all_i) return Y_B;
            bad(I, "math.ult of something that is not an integer");
            return Y_UNK;
          default: return Y_F;  // sqrt, sin, cos, tan, asin, acos, atan, exp, log
        }
      }
      case IExpr::Index: {  // an element of the array part: a number, whose kind the element says
        Ty a = ex(I, e->kids[0]), b = ex(I, e->kids[1]);
        if (a == Y_UNK || b == Y_UNK) return Y_UNK;
        if (a != Y_T) {
          bad(I, "an indexed value that is not a table");
          return Y_UNK;
        }
        if (b != Y_I && b != Y_N) {  // (an N: an integer, or a float with an integer value, which is that key; any other abandons the run)
          bad(I, "a table element at a key that is not an integer");
          return Y_UNK;
        }
        return Y_N;
      }
      case IExpr::Len: {
        Ty a = ex(I, e->kids[0]);
        if (a == Y_UNK) return Y_UNK;
        if (a != Y_T) {
          bad(I, "the length of a value that is not a table");
          return Y_UNK;
        }
        return Y_I;
      }
      case IExpr::Coal: {  // `a ?? b`: a value is never nil, so the result is a; a call that returns nothing is nil, and the result b
        Ty a = ex(I, e->kids[0]), b = ex(I, e->kids[1]);
        if (a == Y_UNK) return Y_UNK;
        if (is_val(a)) return a;
        if (a != Y_V) {
          bad(I, "the left operand of '??' has no value of a storable type");
          return Y_UNK;
        }
        if (b == Y_UNK || !need_val(I, b, "the right operand of '??'")) return Y_UNK;
        return b;
      }
      case IExpr::Cond: {  // `c ? a : b`: two numbers (an integer and a float make an N), or two booleans
        cond(I, e->kids[0]);
        Ty a = ex(I, e->kids[1]), b = ex(I, e->kids[2]);
        if (a == Y_UNK || b == Y_UNK) return Y_UNK;
        if (a == b && is_val(a)) return a;
        if (is_num(a) && is_num(b)) return Y_N;
        bad(I, "the two values of a conditional expression have different types");
        return Y_UNK;
      }
      case IExpr::Call: {
        bool known = true;
        std::vector<Ty> sig;
        for (IExpr* k : e->kids) {
          Ty t = ex(I, k);
          if (t == Y_UNK) known = false;
          else if (t != Y_T && !need_val(I, t, "an argument")) known = false;  // (a table is passed on as it is: the callee reads it)
          sig.push_back(t);
        }
        if (!known) return Y_UNK;
        const Dep& d = P.deps[static_cast<std::size_t>(e->dep)];
        int ci = get_inst(d.callee, sig);
        if (ci < 0) {
          bad(I, error);
          return Y_UNK;
        }
        I.cinst[static_cast<std::size_t>(e->id)] = ci;
        return insts[static_cast<std::size_t>(ci)].ret;
      }
      case IExpr::NCall: {
        bool known = true;
        for (std::size_t i = 0; i < e->kids.size(); ++i) {
          Ty t = ex(I, e->kids[i]);
          if (t == Y_UNK) {
            known = false;
            continue;
          }
          if (!need_val(I, t, "an argument")) {
            known = false;
            continue;
          }
          char want = e->nsig[i];
          bool fits = want == 'n' ? is_num(t) : t == sig_ty(want);
          if (!fits) {
            bad(I, std::string("an argument of type ") + ty_ch(t) + " to a native whose tier signature wants " + want);
            known = false;
          }
        }
        if (!known) return Y_UNK;
        return sig_ty(e->nsig[e->nsig.size() - 1]);
      }
    }
    return Y_UNK;
  }

  void st(Inst& I, IStmt* s) {
    switch (s->k) {
      case IStmt::Block:
        for (IStmt* b : s->blocks) st(I, b);
        break;
      case IStmt::Decl:
      case IStmt::Assign:
        for (std::size_t i = 0; i < s->exprs.size(); ++i) {
          Ty t = ex(I, s->exprs[i]);
          if (!need_val(I, t, "a value that is assigned")) continue;
          int var = s->vars[i];
          if (var >= 0) join(I, I.vty[static_cast<std::size_t>(var)], t, "a variable");
          else join(I, fvty[static_cast<std::size_t>(proto(I).fvbase - 1 - var)], t, "an assigned upvalue");
        }
        break;
      case IStmt::If:
        for (IExpr* c : s->exprs) cond(I, c);
        for (IStmt* b : s->blocks) st(I, b);
        break;
      case IStmt::While:
        cond(I, s->exprs[0]);
        st(I, s->blocks[0]);
        break;
      case IStmt::Repeat:
        st(I, s->blocks[0]);
        cond(I, s->exprs[0]);
        break;
      case IStmt::For: {
        if (s->osr) {  // the loop of a unit for on-stack replacement: its header has run, and says which kind of loop it is
          join(I, I.vty[static_cast<std::size_t>(s->vars[0])], s->osr == 2 ? Y_I : Y_F, "a loop variable");
          st(I, s->blocks[0]);
          break;
        }
        Ty ts[3] = {Y_UNK, Y_UNK, Y_I};
        bool known = true;
        for (std::size_t i = 0; i < s->exprs.size(); ++i) {
          ts[i] = ex(I, s->exprs[i]);
          if (ts[i] == Y_UNK) known = false;
          else if (!is_num(ts[i])) {
            bad(I, "a 'for' loop over a boolean or a non-value");
            known = false;
          } else if (ts[i] == Y_N && i != 1) {  // whether the loop counts in integers or in floats depends on these two
            bad(I, "a 'for' loop whose start or step is an integer or a float as the run goes");
            known = false;
          }
        }
        if (known) join(I, I.vty[static_cast<std::size_t>(s->vars[0])], ts[0] == Y_I && ts[2] == Y_I ? Y_I : Y_F, "a loop variable");
        st(I, s->blocks[0]);
        break;
      }
      case IStmt::Return: {
        if (s->exprs.empty()) {
          join(I, I.ret, Y_V, "the result of a function");
        } else {
          Ty t = ex(I, s->exprs[0]);
          if (need_val(I, t, "a returned value")) join(I, I.ret, t, "the result of a function");
        }
        break;
      }
      case IStmt::Break: break;
      case IStmt::Continue: break;
      case IStmt::CallStat: ex(I, s->exprs[0]); break;
      case IStmt::Store: {  // a number into a table at an integer key
        Ty a = ex(I, s->exprs[0]), b = ex(I, s->exprs[1]), c = ex(I, s->exprs[2]);
        if (a == Y_UNK || b == Y_UNK || c == Y_UNK) break;
        if (a != Y_T) bad(I, "a store into a value that is not a table");
        else if (b != Y_I && b != Y_N) bad(I, "a table store at a key that is not an integer");
        else if (!is_num(c)) bad(I, "a table store of a value that is not a number");
        break;
      }
    }
  }

  void cond(Inst& I, IExpr* c) {
    Ty t = ex(I, c);
    if (t == Y_V) bad(I, "a condition that is a call returning nothing");
  }

  void pass(Inst& I) {
    ProtoIR& P = proto(I);
    I.bad.clear();  // what is wrong with the types as they stand now; they widen while the rounds go on
    st(I, P.body);
    if (!P.osr && can_complete(P.body)) join(I, I.ret, Y_V, "the result of a function");  // a loop that is taken over ends normally and returns nothing
  }

  std::vector<char> live;  // the instances the root function can reach; the others came from types that have widened since

  // Types the unit for the root function with SIG. False with ERROR set when it is not a kernel with those argument types.
  bool run(const std::vector<Ty>& sig) {
    if (get_inst(0, sig) < 0) return false;
    int round = 0;
    for (; round < 400; ++round) {
      changed = false;
      for (std::size_t i = 0; i < insts.size(); ++i) pass(insts[i]);
      if (!error.empty()) return false;
      if (!changed) break;
    }
    if (round >= 400) {
      error = "the types do not settle";
      return false;
    }
    // A call made with an argument of a type that was widened later left an instance behind that nothing calls any more.
    live.assign(insts.size(), 0);
    live[0] = 1;
    std::vector<int> work(1, 0);
    while (!work.empty()) {
      int n = work.back();
      work.pop_back();
      for (int c : insts[static_cast<std::size_t>(n)].cinst)
        if (c >= 0 && !live[static_cast<std::size_t>(c)]) {
          live[static_cast<std::size_t>(c)] = 1;
          work.push_back(c);
        }
    }
    for (std::size_t n = 0; n < insts.size(); ++n) {
      if (!live[n]) continue;
      Inst& I = insts[n];
      ProtoIR& P = proto(I);
      if (!I.bad.empty()) {
        error = I.bad;
        return false;
      }
      if (I.ret == Y_UNK) I.ret = Y_V;  // never returns (an endless loop)
      for (Ty t : I.vty)
        if (t == Y_UNK) {
          error = "a variable whose type cannot be determined";
          return false;
        }
      for (std::size_t i = 0; i < P.exprs.size(); ++i)
        if (I.ety[i] == Y_UNK) {
          error = "an expression whose type cannot be determined (a recursion that never returns a value?)";
          return false;
        }
#if defined(__aarch64__) || defined(__FP_FAST_FMA) || defined(__ARM_FEATURE_FMA)
      // The C compiler of the generated code fuses a multiplication and an addition on this target unless told not to, which
      // changes the last bit of a float result; the interpreter never fuses. Float kernels stay interpreted here (untested: it
      // needs such a host).
      for (Ty t : I.vty)
        if (t == Y_F || t == Y_N) {
          error = "floating point on a target that fuses multiply-add";
          return false;
        }
      for (Ty t : I.ety)
        if (t == Y_F || t == Y_N) {
          error = "floating point on a target that fuses multiply-add";
          return false;
        }
#endif
    }
    return true;
  }
};

// ================================================================================================================================
// source text
// ================================================================================================================================
std::string num(long long v) {
  char buf[40];
  std::snprintf(buf, sizeof buf, "%lld", v);
  return buf;
}

const char* kPreamble =
    "// generated by the nfcast tier (docs/notes/ast.md); do not edit\n"
    "#define NFCAST_RT_GENERATED 1\n"
    "#include <setjmp.h>\n"
    "extern \"C\" { double floor(double); double ceil(double); double fmod(double, double); double pow(double, double); double sqrt(double); double fabs(double); }\n"
    "static double (*volatile nfct_pow_p)(double, double) = pow;\n"  // not foldable by the C compiler: the interpreter calls pow at run time
    "#define NFCR_POW(a, b) nfct_pow_p((a), (b))\n";

const char* kPostRt =
    "static void nfct_bail(nfcr_Ctx* cx) { longjmp(*(jmp_buf*)cx->jb, 1); }\n"
    "static nfcr_i64 nfct_idiv(nfcr_Ctx* cx, nfcr_i64 a, nfcr_i64 b) { if (b == 0) nfct_bail(cx); return nfcr_idiv(a, b); }\n"
    "static nfcr_i64 nfct_imod(nfcr_Ctx* cx, nfcr_i64 a, nfcr_i64 b) { if (b == 0) nfct_bail(cx); return nfcr_imod(a, b); }\n"
    "static nfcr_N nfct_nidiv(nfcr_Ctx* cx, nfcr_N a, nfcr_N b) { if (!(a.f | b.f) && b.w.i == 0) nfct_bail(cx); return nfcr_nidiv(a, b); }\n"
    "static nfcr_N nfct_nmod(nfcr_Ctx* cx, nfcr_N a, nfcr_N b) { if (!(a.f | b.f) && b.w.i == 0) nfct_bail(cx); return nfcr_nmod(a, b); }\n"
    "static nfcr_i64 nfct_ntoi(nfcr_Ctx* cx, nfcr_N n) { nfcr_i64 r = 0; if (!nfcr_ntoi(n, &r)) nfct_bail(cx); return r; }\n"
    "static nfcr_N nfct_fvn(const nfcr_W* p) { nfcr_N n; n.w = p[0]; n.f = p[1].i; return n; }\n"
    "static double nfct_dbl(nfcr_u64 bits) { union { nfcr_u64 u; double d; } x; x.u = bits; return x.d; }\n"
    // The C compiler folds 0.0 / 0.0 to a positive NaN where the interpreter divides at run time and gets the processor's (negative on
    // x86); an operation on two constants, which the parser leaves alone exactly when its result is a NaN, goes through this.
    "static double nfct_id(double x) { return x; }\n"
    "static double (*volatile nfct_opq_p)(double) = nfct_id;\n";

// Only with TierOptions::profile (the text is not in the source otherwise). Each function calls nfct_penter on entry and nfct_pexit
// before every return, so the profiler sees the same enters and exits as a call would make. An abandoned run jumps back to the entry
// with the calls it left open still on the stack of this thread: nfct_punwind closes them, innermost first, so the records alternate.
// A stack deeper than the table is a run abandoned like a too deep recursion (it is then done again in the interpreter).
// The table is allocated at a thread's first enter, not declared as a thread-local array: the profiler runtime's initial-exec
// TLS (lib/prof, nfcxx_alloc_cur) makes the object DF_STATIC_TLS, and dlopen must then fit every thread-local block of the
// object into glibc's static TLS surplus (about 2 KB), which a 16 KB array does not fit ("cannot allocate memory in static
// TLS block"). A pointer and a counter fit.
const char* kProfRt =
    "#include <stdint.h>\n"
    "#include <stdlib.h>\n"
    "extern \"C\" { void __nfcxx_prof_enter(uint32_t site); void __nfcxx_prof_exit(uint32_t site); }\n"
    "#define NFCT_PROF_CAP 4096\n"
    "static __thread uint32_t *nfct_ps;\n"
    "static __thread int nfct_pn = 0;\n"
    "static void nfct_penter(nfcr_Ctx* cx, uint32_t s) {\n"
    "  if (!nfct_ps) nfct_ps = (uint32_t*)calloc(NFCT_PROF_CAP, sizeof(uint32_t));\n"
    "  if (!nfct_ps || nfct_pn >= NFCT_PROF_CAP) nfct_bail(cx);\n"
    "  nfct_ps[nfct_pn++] = s;\n"
    "  __nfcxx_prof_enter(s);\n"
    "}\n"
    "static void nfct_pexit(uint32_t s) {\n"
    "  --nfct_pn;\n"
    "  __nfcxx_prof_exit(s);\n"
    "}\n"
    "static void nfct_punwind(void) {\n"
    "  while (nfct_pn > 0) __nfcxx_prof_exit(nfct_ps[--nfct_pn]);\n"
    "}\n";

struct Gen {
  Unit& U;
  Infer& in;
  std::string cur;  // the statements being written
  int ntmp = 0;
  int inst_idx = 0;
  bool top_used = false;  // a self tail call was written: the body has the label it jumps to
  bool jumps = false;     // a tail call of another instance was written as a jump (tail_jump): the calls go through the wrappers
  std::map<std::string, std::string> nhelpers;  // the functions calls of natives go through (native_helper), by name

  bool count = tier_counts();  // the code counts (tick)
  bool prof = false;      // TierOptions::profile: the functions call the profiler runtime (kProfRt) on entry and before each return

  Gen(Unit& u, Infer& i, bool profile = false) : U(u), in(i), prof(profile) {}

  std::string tmp() { return "t" + num(ntmp++); }
  Inst& inst() { return in.insts[static_cast<std::size_t>(inst_idx)]; }
  ProtoIR& proto() { return *U.protos[static_cast<std::size_t>(inst().proto)]; }
  Ty ty(const IExpr* e) { return inst().ety[static_cast<std::size_t>(e->id)]; }
  static std::string vname(int v) { return "v" + num(v); }

  // The site of the function (the profile's number for it, tier_site).
  std::uint32_t site_of(int p) const { return tier_site(U.protos[static_cast<std::size_t>(p)]->serial, p); }
  // Counts one at SITE of the function being written, in a count run (tier_counts): a statement, so it must be written where the
  // control flow of the program evaluates what is counted. An expression with a site is `impure`, which sees to that.
  void tick(int site) {
    if (count && site >= 0) cur += "++cx->fv[" + num(2 * U.nfv + proto().sbase + site) + "].i;\n";
  }

  // The profiler calls around the function being written (empty when the tier does not profile).
  std::string enter() { return prof ? "nfct_penter(cx, " + num(site_of(inst().proto)) + "u);\n" : ""; }
  std::string leave() { return prof ? "nfct_pexit(" + num(site_of(inst().proto)) + "u);\n" : ""; }
  // What the entry does when a run is abandoned: the calls left open are closed first (plain: as it always was).
  std::string bail_ret() const { return prof ? "{ nfct_punwind(); return 1; }" : "return 1;"; }

  static std::string dbl_lit(double d) {
    if (d != d || d - d != 0) {  // NaN or infinite: by bits
      nfcr_u64 bits;
      std::memcpy(&bits, &d, sizeof bits);
      char buf[48];
      std::snprintf(buf, sizeof buf, "nfct_dbl(0x%llxULL)", static_cast<unsigned long long>(bits));
      return buf;
    }
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.17g", d);
    std::string s = buf;
    if (s.find_first_of(".eE") == std::string::npos) s += ".0";
    if (d == 0 && std::signbit(d)) return "(-0.0)";
    return "(" + s + ")";
  }

  static std::string int_lit(long long v) {
    if (v == static_cast<long long>(-9223372036854775807LL - 1)) return "(-9223372036854775807LL - 1)";
    return "(" + num(v) + "LL)";
  }

  // Does evaluating E run a call, or an operation that can abandon the run? Such expressions keep their order.
  static bool is_bit(int op) {
    return op == AR_BAND || op == AR_BOR || op == AR_BXOR || op == AR_SHL || op == AR_SHR || op == AR_SAR;
  }

  bool impure(const IExpr* e) {
    if (e->k == IExpr::Call || e->k == IExpr::NCall) return true;
    if (e->k == IExpr::Index || e->k == IExpr::Len) return true;  // (can abandon the run, and a call after it may change the table)
    if (count && e->site >= 0) return true;  // a global read that is counted: in its place, and not dropped
    if (e->k == IExpr::Arith) {
      if ((e->op == AR_MOD || e->op == AR_IDIV) && ty(e) != Y_F) {  // two integers at run time may divide by zero
        const IExpr* d = e->kids[1];
        if (!(d->k == IExpr::Const && d->cty == Y_I && d->ci != 0)) return true;
      }
      if (is_bit(e->op) && (ty(e->kids[0]) == Y_N || ty(e->kids[1]) == Y_N)) return true;  // a float without an integer value
    } else if (e->k == IExpr::Unary && e->op == AR_BNOT && ty(e->kids[0]) == Y_N) {
      return true;
    } else if (e->k == IExpr::Math) {  // the ones that can abandon the run
      if ((e->op == MO_FLOOR || e->op == MO_CEIL || e->op == MO_TOINTEGER) && ty(e->kids[0]) != Y_I) return true;
      if (e->op == MO_FMOD && ty(e) == Y_I) return true;
    }
    for (const IExpr* k : e->kids)
      if (impure(k)) return true;
    return false;
  }

  static std::string D(const std::string& s, Ty t) { return t == Y_I ? "((double)(" + s + "))" : t == Y_N ? "nfcr_nd(" + s + ")" : s; }

  // The C expression S, of type FROM, as a value of type TO: a variable, a result or a parameter has the type that all the values
  // put into it fit in.
  static std::string conv(const std::string& s, Ty from, Ty to) {
    if (from == to || to != Y_N) return s;
    return from == Y_I ? "nfcr_ni(" + s + ")" : from == Y_F ? "nfcr_nf(" + s + ")" : s;
  }

  static std::string zero(Ty t) { return t == Y_F ? "0.0" : t == Y_N ? "nfcr_ni(0)" : "0"; }

  // An operand of a bitwise operator, as an integer.
  static std::string toi(const std::string& s, Ty t) { return t == Y_N ? "nfct_ntoi(cx, " + s + ")" : s; }

  // The operands in order. An operand with side effects that is followed by another one goes into a temporary first, so that C's
  // unspecified order of evaluation cannot make an endless loop in the second win over an error in the first.
  std::vector<std::string> operands(const std::vector<IExpr*>& kids) {
    std::vector<std::string> r(kids.size());
    int last = -1;
    for (std::size_t i = 0; i < kids.size(); ++i)
      if (impure(kids[i])) last = static_cast<int>(i);
    for (std::size_t i = 0; i < kids.size(); ++i) {
      r[i] = ex(kids[i]);
      if (static_cast<int>(i) < last && impure(kids[i])) {
        std::string t = tmp();
        cur += std::string(ty_c(ty(kids[i]) == Y_V ? Y_I : ty(kids[i]))) + " " + t + " = " + r[i] + ";\n";
        r[i] = t;
      }
    }
    return r;
  }

  std::string cond(IExpr* e) {
    switch (e->k) {
      case IExpr::And:
      case IExpr::Or: {
        bool is_and = e->k == IExpr::And;
        std::string a = cond(e->kids[0]);
        if (!impure(e->kids[1])) {
          std::string b = cond(e->kids[1]);
          return "(" + a + (is_and ? " && " : " || ") + b + ")";
        }
        std::string t = tmp();
        cur += "int " + t + " = " + a + ";\nif (" + (is_and ? "" : "!") + t + ") {\n";
        std::string b = cond(e->kids[1]);
        cur += t + " = " + b + ";\n}\n";
        return t;
      }
      case IExpr::Unary:
        if (e->op == OPX_NOT) return "(!" + cond(e->kids[0]) + ")";
        break;
      default: break;
    }
    Ty t = ty(e);
    std::string s = ex(e);
    if (t == Y_B || t == Y_Q) return s;
    if (!impure(e)) return "1";
    return "((void)(" + s + "), 1)";
  }

  // The read of a table element (IExpr::Index): the array part of the interpreter's Table, at the offsets of this build (the text of
  // a unit that reads one depends on them, and so does its place in the cache). Key K of table T is arr[k - 1] for 1 <= k <= asize;
  // an integer or a float there is the value, and anything else (a key outside the array part, a nil, a boolean, a string, a
  // table: a hole, the hash part, a metatable's answer or an error in the interpreter) abandons the run. arr and asize are read at
  // every access: a native the code calls may grow the table.
  static std::string index_helper() {
    const TableLayout& L = table_layout();
    return "static nfcr_N nfct_idx(nfcr_Ctx* cx, nfcr_i64 t, nfcr_i64 k) {\n"
           "  const unsigned char* tb = (const unsigned char*)t;\n"
           "  nfcr_u64 i = (nfcr_u64)k - 1u;\n"
           "  nfcr_N n;\n  n.w.i = 0;\n  n.f = 0;\n"
           "  if (i >= (nfcr_u64)*(const unsigned*)(tb + " + num(L.asize) + ")) nfct_bail(cx);\n"
           "  const unsigned char* e = *(const unsigned char* const*)(tb + " + num(L.arr) + ") + i * 16u;\n"
           "  if (e[0] == " + num(T_INT) + ") n.w.i = *(const nfcr_i64*)(e + 8);\n"
           "  else if (e[0] == " + num(T_FLT) + ") { n.w.i = *(const nfcr_i64*)(e + 8); n.f = 1; }\n"  // (the bits, as nfct_st writes them: one type for the payload)
           "  else nfct_bail(cx);\n"
           "  return n;\n}\n";
  }

  // `#t` (IExpr::Len): Table::length, the border in the array part. A metatable (it may have a __len) abandons the run.
  static std::string len_helper() {
    const TableLayout& L = table_layout();
    return "static nfcr_i64 nfct_len(nfcr_Ctx* cx, nfcr_i64 t) {\n"
           "  const unsigned char* tb = (const unsigned char*)t;\n"
           "  if (*(void* const*)(tb + " + num(L.meta) + ") != 0) nfct_bail(cx);\n"
           "  nfcr_u64 n = (nfcr_u64)*(const unsigned*)(tb + " + num(L.asize) + ");\n"
           "  const unsigned char* ar = *(const unsigned char* const*)(tb + " + num(L.arr) + ");\n"
           "  if (n == 0 || ar[(n - 1u) * 16u] != 0) return (nfcr_i64)n;\n"
           "  nfcr_u64 lo = 0;\n"
           "  while (n - lo > 1) {\n"
           "    nfcr_u64 m = lo + (n - lo) / 2;\n"
           "    if (ar[(m - 1u) * 16u] == 0) n = m;\n"
           "    else lo = m;\n  }\n"
           "  return (nfcr_i64)lo;\n}\n";
  }

  // The store of a table element (IStmt::Store; docs/notes/ast.md, "Table stores in the C tier"). In place when the table has no
  // metatable, the undo log has room and the key is in the array part, or one past its end with room there and nothing in the hash
  // part (what Table::set_int does for an append that neither allocates nor takes keys over from the hash part): what the key had
  // (the element, or nil) goes into the log (the engine puts it back when the run is abandoned) and the new element is written, its
  // tag as a byte and its payload. Every other store is the engine's (nfcr_Ctx::tset), which abandons the run for a table with a
  // metatable or a log that cannot grow.
  static std::string store_helper() {
    const TableLayout& L = table_layout();
    return "static void nfct_st(nfcr_Ctx* cx, nfcr_i64 t, nfcr_i64 k, nfcr_i64 w, nfcr_i64 tag) {\n"
           "  unsigned char* tb = (unsigned char*)t;\n"
           "  nfcr_u64 i = (nfcr_u64)k - 1u;\n"
           "  if (*(void* const*)(tb + " + num(L.meta) + ") == 0 && cx->logn < cx->logcap) {\n"
           "    nfcr_u64 n = (nfcr_u64)*(const unsigned*)(tb + " + num(L.asize) + ");\n"
           "    unsigned char* ar = *(unsigned char* const*)(tb + " + num(L.arr) + ");\n"
           "    nfcr_W* l = cx->log + cx->logn * 4;\n"
           "    if (i < n) {\n"
           "      unsigned char* e = ar + i * 16u;\n"
           "      l[0].i = t;\n      l[1].i = k;\n      l[2].i = e[0];\n      l[3].i = *(const nfcr_i64*)(e + 8);\n"
           "      cx->logn = cx->logn + 1;\n"
           "      e[0] = (unsigned char)tag;\n      *(nfcr_i64*)(e + 8) = w;\n"
           "      return;\n    }\n"
           "    if (i == n && n < (nfcr_u64)*(const unsigned*)(tb + " + num(L.acap) + ") && *(const unsigned*)(tb + " + num(L.hused) + ") == 0) {\n"
           "      unsigned char* e = ar + i * 16u;\n"
           "      l[0].i = t;\n      l[1].i = k;\n      l[2].i = " + num(kLogAppend) + ";\n      l[3].i = 0;\n"
           "      cx->logn = cx->logn + 1;\n"
           "      e[0] = (unsigned char)tag;\n      *(nfcr_i64*)(e + 8) = w;\n"
           "      *(unsigned*)(tb + " + num(L.asize) + ") = (unsigned)(n + 1u);\n"
           "      return;\n    }\n"
           "  }\n"
           "  if (cx->tset(cx, t, k, w, tag)) nfct_bail(cx);\n}\n"
           "static void nfct_sti(nfcr_Ctx* cx, nfcr_i64 t, nfcr_i64 k, nfcr_i64 v) { nfct_st(cx, t, k, v, " + num(T_INT) + "); }\n"
           "static void nfct_stf(nfcr_Ctx* cx, nfcr_i64 t, nfcr_i64 k, double v) { nfcr_W x; x.d = v; nfct_st(cx, t, k, x.i, " + num(T_FLT) + "); }\n"
           "static void nfct_stn(nfcr_Ctx* cx, nfcr_i64 t, nfcr_i64 k, nfcr_N v) { nfct_st(cx, t, k, v.w.i, v.f ? " + num(T_FLT) + " : " + num(T_INT) + "); }\n";
  }

  // The checkpoint of a loop that was taken over and whose unit stores into tables, at the top of an iteration: once the undo log
  // holds nfcr_Ctx::logck stores, the live locals go into nfcr_Ctx::ck as writeback() puts them into O, then the state of a `for`
  // (STATE writes it, into the words after them), and the engine empties the log. A run that is abandoned later goes on in the
  // interpreter from there.
  bool checkpoints() { return U.stores && inst_idx == 0 && is_osr(); }
  void checkpoint(const std::string& state = std::string()) {
    if (!checkpoints()) return;
    cur += "if (cx->logn >= cx->logck) {\nnfcr_W* o = cx->ck;\n";
    writeback();
    cur += state + "cx->ckpt(cx);\n}\n";
  }

  // A helper of the math operations, emitted once per unit and only when used (so a unit without them has the text it always had).
  // The libm functions are called through pointers the C compiler cannot see through: it would fold `sin(0.5)` with its own correctly
  // rounded result where the interpreter calls the library (as for pow).
  std::string mh(const std::string& name) {
    static const struct {
      const char* name;
      const char* text;
    } defs[] = {
        {"nfct_ffloor", "static nfcr_i64 nfct_ffloor(nfcr_Ctx* cx, double d) { nfcr_i64 r = 0; if (!nfcr_f2i(floor(d), &r)) nfct_bail(cx); return r; }\n"},
        {"nfct_fceil", "static nfcr_i64 nfct_fceil(nfcr_Ctx* cx, double d) { nfcr_i64 r = 0; if (!nfcr_f2i(ceil(d), &r)) nfct_bail(cx); return r; }\n"},
        {"nfct_nfloor", "static nfcr_i64 nfct_nfloor(nfcr_Ctx* cx, nfcr_N n) { nfcr_i64 r = n.w.i; if (n.f && !nfcr_f2i(floor(n.w.d), &r)) nfct_bail(cx); return r; }\n"},
        {"nfct_nceil", "static nfcr_i64 nfct_nceil(nfcr_Ctx* cx, nfcr_N n) { nfcr_i64 r = n.w.i; if (n.f && !nfcr_f2i(ceil(n.w.d), &r)) nfct_bail(cx); return r; }\n"},
        {"nfct_ftoint", "static nfcr_i64 nfct_ftoint(nfcr_Ctx* cx, double d) { nfcr_i64 r = 0; if (!nfcr_f2i(d, &r)) nfct_bail(cx); return r; }\n"},
        {"nfct_nabs", "static nfcr_N nfct_nabs(nfcr_N n) { return n.f ? nfcr_nf(fabs(n.w.d)) : nfcr_ni(nfcr_iabs(n.w.i)); }\n"},
        // math.min and math.max keep the first of two arguments that are not ordered (a nan, 0.0 and -0.0): `v < best ? v : best`
        {"nfct_imin", "static nfcr_i64 nfct_imin(nfcr_i64 a, nfcr_i64 b) { return b < a ? b : a; }\n"},
        {"nfct_imax", "static nfcr_i64 nfct_imax(nfcr_i64 a, nfcr_i64 b) { return a < b ? b : a; }\n"},
        {"nfct_fmin", "static double nfct_fmin(double a, double b) { return b < a ? b : a; }\n"},
        {"nfct_fmax", "static double nfct_fmax(double a, double b) { return a < b ? b : a; }\n"},
        {"nfct_nmin", "static nfcr_N nfct_nmin(nfcr_N a, nfcr_N b) { return nfcr_nlt(b, a) ? b : a; }\n"},
        {"nfct_nmax", "static nfcr_N nfct_nmax(nfcr_N a, nfcr_N b) { return nfcr_nlt(a, b) ? b : a; }\n"},
        // math.fmod of two integers: C's remainder (it takes the sign of the dividend); a zero divisor is the interpreter's error
        {"nfct_ifmod", "static nfcr_i64 nfct_ifmod(nfcr_Ctx* cx, nfcr_i64 a, nfcr_i64 b) { if ((nfcr_u64)b + 1u <= 1u) { if (b == 0) nfct_bail(cx); return 0; } return a % b; }\n"},
        {"nfct_sin_p", "extern \"C\" double sin(double);\nstatic double (*volatile nfct_sin_p)(double) = sin;\n"},
        {"nfct_cos_p", "extern \"C\" double cos(double);\nstatic double (*volatile nfct_cos_p)(double) = cos;\n"},
        {"nfct_tan_p", "extern \"C\" double tan(double);\nstatic double (*volatile nfct_tan_p)(double) = tan;\n"},
        {"nfct_asin_p", "extern \"C\" double asin(double);\nstatic double (*volatile nfct_asin_p)(double) = asin;\n"},
        {"nfct_acos_p", "extern \"C\" double acos(double);\nstatic double (*volatile nfct_acos_p)(double) = acos;\n"},
        {"nfct_exp_p", "extern \"C\" double exp(double);\nstatic double (*volatile nfct_exp_p)(double) = exp;\n"},
        {"nfct_log_p", "extern \"C\" double log(double);\nstatic double (*volatile nfct_log_p)(double) = log;\n"},
        {"nfct_atan2_p", "extern \"C\" double atan2(double, double);\nstatic double (*volatile nfct_atan2_p)(double, double) = atan2;\n"},
        {"nfct_fmod_p", "static double (*volatile nfct_fmod_p)(double, double) = fmod;\n"},
    };
    std::string key = "0math:" + name;  // before the native helpers, in a fixed order
    if (!nhelpers.count(key))
      for (const auto& d : defs)
        if (name == d.name) nhelpers[key] = d.text;
    return name;
  }

  // A math library function as an operation (IExpr::Math), with the interpreter's results: nfcast_lib.cpp's m_floor and the others.
  std::string math(IExpr* e) {
    std::vector<std::string> o = operands(e->kids);
    Ty ta = ty(e->kids[0]), rt = ty(e);
    const std::string& a = o[0];
    switch (e->op) {
      case MO_SQRT: return "sqrt(" + D(a, ta) + ")";
      case MO_ABS: return ta == Y_I ? "nfcr_iabs(" + a + ")" : ta == Y_N ? mh("nfct_nabs") + "(" + a + ")" : "fabs(" + a + ")";
      case MO_FLOOR:
      case MO_CEIL: {
        bool fl = e->op == MO_FLOOR;
        if (ta == Y_I) return a;
        return mh(ta == Y_N ? (fl ? "nfct_nfloor" : "nfct_nceil") : (fl ? "nfct_ffloor" : "nfct_fceil")) + "(cx, " + a + ")";
      }
      case MO_TOINTEGER: return ta == Y_I ? a : ta == Y_N ? "nfct_ntoi(cx, " + a + ")" : mh("nfct_ftoint") + "(cx, " + a + ")";
      case MO_MIN:
      case MO_MAX: {
        bool mn = e->op == MO_MIN;
        std::string f = mh(rt == Y_I ? (mn ? "nfct_imin" : "nfct_imax") : rt == Y_F ? (mn ? "nfct_fmin" : "nfct_fmax") : (mn ? "nfct_nmin" : "nfct_nmax"));
        std::string r = conv(o[0], ta, rt);
        for (std::size_t i = 1; i < o.size(); ++i) r = f + "(" + r + ", " + conv(o[i], ty(e->kids[i]), rt) + ")";
        return r;
      }
      case MO_FMOD: {
        Ty tb = ty(e->kids[1]);
        if (rt == Y_I) return mh("nfct_ifmod") + "(cx, " + a + ", " + o[1] + ")";
        return mh("nfct_fmod_p") + "(" + D(a, ta) + ", " + D(o[1], tb) + ")";
      }
      case MO_ULT: return "((nfcr_u64)" + a + " < (nfcr_u64)" + o[1] + ")";
      case MO_ATAN: return mh("nfct_atan2_p") + "(" + D(a, ta) + ", " + (o.size() > 1 ? D(o[1], ty(e->kids[1])) : std::string("1.0")) + ")";
      case MO_SIN: return mh("nfct_sin_p") + "(" + D(a, ta) + ")";
      case MO_COS: return mh("nfct_cos_p") + "(" + D(a, ta) + ")";
      case MO_TAN: return mh("nfct_tan_p") + "(" + D(a, ta) + ")";
      case MO_ASIN: return mh("nfct_asin_p") + "(" + D(a, ta) + ")";
      case MO_ACOS: return mh("nfct_acos_p") + "(" + D(a, ta) + ")";
      case MO_EXP: return mh("nfct_exp_p") + "(" + D(a, ta) + ")";
      default: return mh("nfct_log_p") + "(" + D(a, ta) + ")";  // MO_LOG, one argument
    }
  }

  std::string ex(IExpr* e) {
    switch (e->k) {
      case IExpr::Const:
        if (e->cty == Y_I) return int_lit(e->ci);
        if (e->cty == Y_F) return dbl_lit(e->cd);
        return e->ci ? "1" : "0";
      case IExpr::Var: return vname(e->var);
      case IExpr::Free: {
        tick(e->site);
        Ty ft = in.fvty[static_cast<std::size_t>(proto().fvbase + e->fv)];
        std::string a = "cx->fv[" + num(2 * (proto().fvbase + e->fv)) + "]";
        if (ft == Y_N) return "nfct_fvn(&" + a + ")";
        return ft == Y_F ? a + ".d" : (ft == Y_B ? "(int)" + a + ".i" : a + ".i");
      }
      case IExpr::Arith: {
        Ty ta = ty(e->kids[0]), tb = ty(e->kids[1]), rt = ty(e);
        std::vector<std::string> o = operands(e->kids);
        bool ii = ta == Y_I && tb == Y_I;
        if (e->kids[0]->k == IExpr::Const && e->kids[1]->k == IExpr::Const && (!ii || e->op == AR_DIV || e->op == AR_POW) && !is_bit(e->op)) {
          o[0] = "nfct_opq_p(" + D(o[0], ta) + ")";  // not for the C compiler to evaluate
          ta = Y_F;
        }
        const std::string &a = o[0], &b = o[1];
        switch (e->op) {
          case AR_ADD:
          case AR_SUB:
          case AR_MUL: {
            const char* name = e->op == AR_ADD ? "add" : e->op == AR_SUB ? "sub" : "mul";
            const char* sym = e->op == AR_ADD ? " + " : e->op == AR_SUB ? " - " : " * ";
            if (rt == Y_I) return std::string("nfcr_") + name + "(" + a + ", " + b + ")";
            if (rt == Y_N) return std::string("nfcr_n") + name + "(" + conv(a, ta, Y_N) + ", " + conv(b, tb, Y_N) + ")";
            return "(" + D(a, ta) + sym + D(b, tb) + ")";
          }
          case AR_MOD:
          case AR_IDIV: {
            bool mod = e->op == AR_MOD;
            if (rt == Y_F) return std::string(mod ? "nfcr_fmod(" : "nfcr_fidiv(") + D(a, ta) + ", " + D(b, tb) + ")";
            const IExpr* d = e->kids[1];
            bool safe = d->k == IExpr::Const && d->cty == Y_I && d->ci != 0;
            if (rt == Y_I) return std::string(safe ? (mod ? "nfcr_imod(" : "nfcr_idiv(") : (mod ? "nfct_imod(cx, " : "nfct_idiv(cx, ")) + a + ", " + b + ")";
            return std::string(safe ? (mod ? "nfcr_nmod(" : "nfcr_nidiv(") : (mod ? "nfct_nmod(cx, " : "nfct_nidiv(cx, ")) + conv(a, ta, Y_N) + ", " + conv(b, tb, Y_N) + ")";
          }
          case AR_DIV: return "(" + D(a, ta) + " / " + D(b, tb) + ")";
          case AR_POW: return "nfcr_fpow(" + D(a, ta) + ", " + D(b, tb) + ")";
          case AR_BAND: return "(" + toi(a, ta) + " & " + toi(b, tb) + ")";
          case AR_BOR: return "(" + toi(a, ta) + " | " + toi(b, tb) + ")";
          case AR_BXOR: return "(" + toi(a, ta) + " ^ " + toi(b, tb) + ")";
          case AR_SHL: return "nfcr_shl(" + toi(a, ta) + ", " + toi(b, tb) + ")";
          case AR_SAR: return "nfcr_sar(" + toi(a, ta) + ", " + toi(b, tb) + ")";
          default: return "nfcr_shr(" + toi(a, ta) + ", " + toi(b, tb) + ")";
        }
      }
      case IExpr::Math: return math(e);
      case IExpr::Index: {
        std::vector<std::string> o = operands(e->kids);
        if (!nhelpers.count("0idx")) nhelpers["0idx"] = index_helper();
        return "nfct_idx(cx, " + o[0] + ", " + toi(o[1], ty(e->kids[1])) + ")";
      }
      case IExpr::Len: {
        std::string t = ex(e->kids[0]);
        if (!nhelpers.count("0len")) nhelpers["0len"] = len_helper();
        return "nfct_len(cx, " + t + ")";
      }
      case IExpr::Coal: {
        if (ty(e->kids[0]) != Y_V) return ex(e->kids[0]);  // never nil: the right operand is not evaluated
        cur += ex(e->kids[0]) + ";\n";  // a call that returns nothing: nil
        return ex(e->kids[1]);
      }
      case IExpr::Unary: {
        if (e->op == OPX_NOT) return "(!" + cond(e->kids[0]) + ")";
        std::string a = ex(e->kids[0]);
        Ty ta = ty(e->kids[0]);
        if (e->op == AR_UNM) return ta == Y_I ? "nfcr_neg(" + a + ")" : ta == Y_N ? "nfcr_nneg(" + a + ")" : "(-" + a + ")";
        return "(~" + toi(a, ta) + ")";
      }
      case IExpr::Cmp: {
        Ty ta = ty(e->kids[0]), tb = ty(e->kids[1]);
        std::vector<std::string> o = operands(e->kids);
        const std::string &a = o[0], &b = o[1];
        if (ta == Y_N || tb == Y_N) {
          std::string na = conv(a, ta, Y_N), nb = conv(b, tb, Y_N);
          switch (e->op) {
            case CMP_LT: return "nfcr_nlt(" + na + ", " + nb + ")";
            case CMP_LE: return "nfcr_nle(" + na + ", " + nb + ")";
            case CMP_GT: return "nfcr_nlt(" + nb + ", " + na + ")";
            default: return "nfcr_nle(" + nb + ", " + na + ")";
          }
        }
        if (ta == tb) {
          const char* sym = e->op == CMP_LT ? " < " : e->op == CMP_LE ? " <= " : e->op == CMP_GT ? " > " : " >= ";
          return "(" + a + sym + b + ")";
        }
        bool int_first = ta == Y_I;
        switch (e->op) {
          case CMP_LT: return int_first ? "nfcr_lt_if(" + a + ", " + b + ")" : "nfcr_lt_fi(" + a + ", " + b + ")";
          case CMP_LE: return int_first ? "nfcr_le_if(" + a + ", " + b + ")" : "nfcr_le_fi(" + a + ", " + b + ")";
          case CMP_GT: return int_first ? "nfcr_lt_fi(" + b + ", " + a + ")" : "nfcr_lt_if(" + b + ", " + a + ")";
          default: return int_first ? "nfcr_le_fi(" + b + ", " + a + ")" : "nfcr_le_if(" + b + ", " + a + ")";
        }
      }
      case IExpr::Eq: {
        Ty ta = ty(e->kids[0]), tb = ty(e->kids[1]);
        std::vector<std::string> o = operands(e->kids);
        std::string r;
        if (ta == Y_N || tb == Y_N) r = "nfcr_neq(" + conv(o[0], ta, Y_N) + ", " + conv(o[1], tb, Y_N) + ")";
        else if (ta == tb) r = "(" + o[0] + " == " + o[1] + ")";
        else if (ta == Y_I) r = "nfcr_eq_if(" + o[0] + ", " + o[1] + ")";
        else r = "nfcr_eq_if(" + o[1] + ", " + o[0] + ")";
        return e->neg ? "(!" + r + ")" : r;
      }
      case IExpr::And:
      case IExpr::Or: {
        Ty t = ty(e);
        bool is_and = e->k == IExpr::And;
        if (t == Y_B || t == Y_Q) return cond(e);
        // The left operand is a number, which is always true: `a and b` is b, `a or b` is a (and b is never evaluated).
        std::string a = ex(e->kids[0]);
        if (!is_and) return a;
        if (impure(e->kids[0])) cur += "(void)(" + a + ");\n";
        return ex(e->kids[1]);
      }
      case IExpr::Cond: {  // each value is evaluated only when it is chosen (statements a value needs stay in its branch)
        Ty t = ty(e), ta = ty(e->kids[1]), tb = ty(e->kids[2]);
        std::string c = cond(e->kids[0]);
        if (!impure(e->kids[1]) && !impure(e->kids[2]))
          return "(" + c + " ? " + conv(ex(e->kids[1]), ta, t) + " : " + conv(ex(e->kids[2]), tb, t) + ")";
        std::string r = tmp();
        cur += std::string(ty_c(t)) + " " + r + ";\nif (" + c + ") {\n";
        std::string va = ex(e->kids[1]);
        cur += r + " = " + conv(va, ta, t) + ";\n} else {\n";
        std::string vb = ex(e->kids[2]);
        cur += r + " = " + conv(vb, tb, t) + ";\n}\n";
        return r;
      }
      case IExpr::Call: {
        const Dep& d = proto().deps[static_cast<std::size_t>(e->dep)];
        (void)d;
        tick(e->site);
        std::vector<std::string> o = operands(e->kids);
        std::string s = "nfct_c" + num(inst().cinst[static_cast<std::size_t>(e->id)]) + "(cx";
        for (const std::string& a : o) s += ", " + a;
        return s + ")";
      }
      case IExpr::NCall: {
        std::vector<std::string> o = operands(e->kids);
        std::string s = native_helper(e) + "(cx";
        for (const std::string& a : o) s += ", " + a;
        return s + ")";
      }
    }
    return "0";
  }

  // The function a call of a native goes through: it packs the arguments into words, calls the engine (nfcr_Ctx::ncall), abandons the
  // run when the engine says so and returns the result. One per native of the unit and combination of argument types.
  std::string native_helper(const IExpr* e) {
    int k = proto().nbase + e->dep;
    std::string args;
    for (const IExpr* a : e->kids) args += ty_ch(ty(a));
    Ty r = ty(e);
    std::string name = "nfct_n" + num(k) + "_" + args + "_" + ty_ch(r);
    if (nhelpers.count(name)) return name;
    std::size_t n = e->kids.size();
    std::string d = "static " + std::string(ty_c(r)) + " " + name + "(nfcr_Ctx* cx";
    for (std::size_t i = 0; i < n; ++i) d += std::string(", ") + ty_c(ty(e->kids[i])) + " a" + num(static_cast<long long>(i));
    d += ") {\nnfcr_W w[" + num(static_cast<long long>(n ? 2 * n : 1)) + "], r[2];\n";
    for (std::size_t i = 0; i < n; ++i) {
      std::string a = "a" + num(static_cast<long long>(i)), w0 = "w[" + num(static_cast<long long>(2 * i)) + "]",
                  w1 = "w[" + num(static_cast<long long>(2 * i + 1)) + "]";
      switch (ty(e->kids[i])) {
        case Y_F: d += w0 + ".d = " + a + "; " + w1 + ".i = 1;\n"; break;
        case Y_B: d += w0 + ".i = " + a + "; " + w1 + ".i = 2;\n"; break;
        case Y_N: d += w0 + " = " + a + ".w; " + w1 + ".i = " + a + ".f;\n"; break;
        default: d += w0 + ".i = " + a + "; " + w1 + ".i = 0;\n"; break;
      }
    }
    d += "if (cx->ncall(cx, " + num(k) + ", w, r)) nfct_bail(cx);\n";
    switch (r) {
      case Y_I: d += "return r[0].i;\n"; break;
      case Y_F: d += "return r[0].d;\n"; break;
      case Y_B: d += "return (int)r[0].i;\n"; break;
      case Y_N: d += "return nfct_fvn(r);\n"; break;
      default: break;
    }
    nhelpers[name] = d + "}\n";
    return name;
  }

  // The body of a loop: its own block (a `continue` jumps out of it, past no declaration), then the label a `continue` goes to, at
  // the end of the iteration (before the increment of a `for`, the condition of a `repeat`).
  std::vector<std::string> conts_;
  void loop_body(const IStmt* loop) {
    conts_.push_back("nfct_k" + num(ntmp++));
    cur += "{\n";
    tick(loop->site);
    emit_block(loop->blocks[0]);
    cur += "}\n" + conts_.back() + ":;\n";
    conts_.pop_back();
  }

  void emit_block(const IStmt* s) {
    if (s->k == IStmt::Block) {
      for (const IStmt* b : s->blocks) stmt(b);
    } else {
      stmt(s);
    }
  }

  // Runs F with the output redirected, and returns what it wrote.
  template <class F>
  std::string capture(F f) {
    std::string saved;
    saved.swap(cur);
    f();
    std::string out;
    out.swap(cur);
    cur.swap(saved);
    return out;
  }

  void emit_if(const IStmt* s, std::size_t k) {
    std::string c = cond(s->exprs[k]);
    cur += "if (" + c + ") {\n";
    emit_block(s->blocks[k]);
    cur += "}";
    if (k + 1 < s->exprs.size()) {
      cur += " else {\n";
      emit_if(s, k + 1);
      cur += "}\n";
    } else if (s->has_else) {
      cur += " else {\n";
      emit_block(s->blocks.back());
      cur += "}\n";
    } else {
      cur += "\n";
    }
  }

  // The C statement that stores S, the C expression for the value of E, in the variable VAR (a negative VAR is the upvalue -1 - VAR).
  std::string store(int var, const IExpr* e, const std::string& s) {
    if (var >= 0) return vname(var) + " = " + conv(s, ty(e), inst().vty[static_cast<std::size_t>(var)]) + ";\n";
    int g = proto().fvbase - 1 - var;
    Ty st = in.fvty[static_cast<std::size_t>(g)];
    std::string a = "cx->fv[" + num(2 * g) + "]";
    if (st == Y_N) {
      std::string t = tmp();
      return "{ nfcr_N " + t + " = " + conv(s, ty(e), Y_N) + "; " + a + " = " + t + ".w; cx->fv[" + num(2 * g + 1) + "].i = " + t + ".f; }\n";
    }
    return a + (st == Y_F ? ".d" : ".i") + " = " + s + ";\n";
  }

  void stmt(const IStmt* s) {
    switch (s->k) {
      case IStmt::Block: emit_block(s); break;
      case IStmt::Decl:
      case IStmt::Assign: {
        std::vector<std::string> o = operands(s->exprs);
        if (s->vars.size() == 1) {
          cur += store(s->vars[0], s->exprs[0], o[0]);
          break;
        }
        if (s->k == IStmt::Decl) {  // new variables: nothing the values read changes
          for (std::size_t i = 0; i < s->vars.size(); ++i) cur += store(s->vars[i], s->exprs[i], o[i]);
          break;
        }
        std::vector<std::string> t;
        for (std::size_t i = 0; i < s->vars.size(); ++i) {
          t.push_back(tmp());
          cur += std::string(ty_c(ty(s->exprs[i]))) + " " + t[i] + " = " + o[i] + ";\n";
        }
        for (std::size_t i = s->vars.size(); i > 0; --i) cur += store(s->vars[i - 1], s->exprs[i - 1], t[i - 1]);  // right to left, as the interpreter stores
        break;
      }
      case IStmt::If: emit_if(s, 0); break;
      case IStmt::While: {
        std::string c;
        std::string pre = capture([&] { c = cond(s->exprs[0]); });
        if (pre.empty() && !(s->osr && checkpoints())) {
          cur += "while (" + c + ") {\n";
        } else {
          cur += "for (;;) {\n";
          if (s->osr) checkpoint();  // before the test, where the interpreter goes on
          cur += pre + "if (!" + c + ") break;\n";
        }
        loop_body(s);
        cur += "}\n";
        break;
      }
      case IStmt::Repeat: {
        cur += "for (;;) {\n";
        if (s->osr) checkpoint();
        loop_body(s);
        std::string c = cond(s->exprs[0]);
        cur += "if (" + c + ") break;\n}\n";
        break;
      }
      case IStmt::For: s->osr ? osr_for(s) : for_loop(s); break;
      case IStmt::Return: {
        if (inst_idx == 0 && is_osr()) {  // the function the loop is in returns: the value goes out through O, after the live locals
          std::size_t at = static_cast<std::size_t>(2 * proto().nparams);
          if (!s->exprs.empty()) {
            Ty rt = inst().ret;
            std::string t = tmp();
            cur += std::string(ty_c(rt)) + " " + t + " = " + conv(ex(s->exprs[0]), ty(s->exprs[0]), rt) + ";\n";
            if (rt == Y_N) cur += "o[" + num(static_cast<long long>(at)) + "] = " + t + ".w;\no[" + num(static_cast<long long>(at) + 1) + "].i = " + t + ".f;\n";
            else if (rt == Y_F) cur += "o[" + num(static_cast<long long>(at)) + "].d = " + t + ";\n";
            else cur += "o[" + num(static_cast<long long>(at)) + "].i = " + t + ";\n";
          }
          writeback();
          cur += leave() + "return 1;\n";
          break;
        }
        if (s->tail && !(inst_idx == 0 && is_osr()) && self_call(s->exprs[0])) {  // not in the loop of an OSR unit, which returns out of its frame
          self_tail(s->exprs[0]);
          break;
        }
        if (s->tail && jump_ok(s->exprs[0])) {
          tail_jump(s->exprs[0]);
          break;
        }
        if (s->exprs.empty()) {
          cur += leave() + "--cx->depth;\nreturn;\n";
        } else {
          std::string v = ex(s->exprs[0]);
          std::string t = tmp();
          Ty rt = inst().ret;
          cur += std::string(ty_c(rt)) + " " + t + " = " + conv(v, ty(s->exprs[0]), rt) + ";\n" + leave() + "--cx->depth;\nreturn " + t + ";\n";
        }
        break;
      }
      case IStmt::Break: cur += "break;\n"; break;
      case IStmt::Continue: cur += "goto " + conts_.back() + ";\n"; break;
      case IStmt::CallStat: {
        std::string v = ex(s->exprs[0]);
        cur += v + ";\n";
        break;
      }
      case IStmt::Store: {  // the table, the key and the value in that order, each in a temporary, then the store
        std::vector<std::string> o = operands(s->exprs);
        if (!nhelpers.count("0st")) nhelpers["0st"] = store_helper();
        Ty vt = ty(s->exprs[2]);
        std::string a = tmp(), b = tmp(), c = tmp();
        cur += "nfcr_i64 " + a + " = " + o[0] + ";\nnfcr_i64 " + b + " = " + toi(o[1], ty(s->exprs[1])) + ";\n" + ty_c(vt) + " " + c + " = " + o[2] + ";\n";
        cur += std::string(vt == Y_I ? "nfct_sti" : vt == Y_F ? "nfct_stf" : "nfct_stn") + "(cx, " + a + ", " + b + ", " + c + ");\n";
        break;
      }
    }
  }

  // A tail call of the function itself, with the arguments of this instance (`return f(n - 1, acc + 1)` in f). The interpreter
  // reuses the frame for it and counts no depth (call_closure), so it is a jump: the arguments are evaluated into temporaries
  // (they read the parameters that are about to change), the parameters take them, and the body starts again after the depth was
  // counted. A call with another instance of the same function (other argument types) is an ordinary call.
  bool self_call(const IExpr* e) {
    return e->k == IExpr::Call && inst().cinst[static_cast<std::size_t>(e->id)] == inst_idx &&
           e->kids.size() == static_cast<std::size_t>(proto().nparams);
  }

  void self_tail(const IExpr* e) {
    Inst& I = inst();
    ProtoIR& P = proto();
    tick(e->site);
    std::vector<std::string> o = operands(e->kids);
    std::vector<std::string> t;
    for (std::size_t k = 0; k < o.size(); ++k) {
      t.push_back(tmp());
      cur += std::string(ty_c(I.sig[k])) + " " + t[k] + " = " + o[k] + ";\n";
    }
    for (std::size_t k = 0; k < o.size(); ++k) {
      int v = P.pvars[k];
      cur += vname(v) + " = " + conv(t[k], I.sig[k], I.vty[static_cast<std::size_t>(v)]) + ";\n";
    }
    cur += "goto nfct_top;\n";
    top_used = true;
  }

  // A tail call of another instance of the unit with the same result (`return g(x)` in f, g not f; a unit that is an OSR loop has
  // none). The interpreter reuses the frame for such a call and counts no depth, so it is not a C call that stays on the stack: the
  // arguments go into the context (words, as the entry trampoline reads them), the target is set and the depth is given back, and the
  // function returns. The wrapper of the call that entered the chain (nfct_cN, see source()) runs the target, with the same depth.
  bool jump_ok(const IExpr* e) {
    if (is_osr() || e->k != IExpr::Call) return false;
    int j = inst().cinst[static_cast<std::size_t>(e->id)];
    const Inst& J = in.insts[static_cast<std::size_t>(j)];
    return j != inst_idx && J.ret == inst().ret && J.ret != Y_V && e->kids.size() == J.sig.size();
  }

  void tail_jump(const IExpr* e) {
    int j = inst().cinst[static_cast<std::size_t>(e->id)];
    const Inst& J = in.insts[static_cast<std::size_t>(j)];
    tick(e->site);
    std::vector<std::string> o = operands(e->kids);
    std::vector<std::string> t;
    for (std::size_t k = 0; k < o.size(); ++k) {
      t.push_back(tmp());
      cur += std::string(ty_c(J.sig[k])) + " " + t[k] + " = " + o[k] + ";\n";
    }
    int off = 0;
    for (std::size_t k = 0; k < o.size(); ++k) {
      Ty ty_k = J.sig[k];
      if (ty_k == Y_N) {
        cur += "cx->targ[" + num(off) + "] = " + t[k] + ".w;\ncx->targ[" + num(off + 1) + "].i = " + t[k] + ".f;\n";
        off += 2;
      } else if (ty_k == Y_F) {
        cur += "cx->targ[" + num(off) + "].d = " + t[k] + ";\n";
        off += 1;
      } else {
        cur += "cx->targ[" + num(off) + "].i = (nfcr_i64)" + t[k] + ";\n";
        off += 1;
      }
    }
    jumps = true;
    cur += "cx->tgt = " + num(j + 1) + ";\n" + leave() + "--cx->depth;\nreturn " + zero(inst().ret) + ";\n";
  }

  // The declarations of the wrappers and of the dispatchers of a unit with tail jumps. A wrapper runs instance IDX and then the
  // targets its tail jumps name, one after another, so that the C stack does not grow with the chain; a dispatcher of result type R
  // runs the instance named by its index with the arguments in the context.
  std::string wrapper_head(int idx) {
    Inst& I = in.insts[static_cast<std::size_t>(idx)];
    ProtoIR& P = *U.protos[static_cast<std::size_t>(I.proto)];
    std::string h = std::string("static ") + ty_c(I.ret) + " nfct_c" + num(idx) + "(nfcr_Ctx* cx";
    for (int k = 0; k < P.nparams; ++k) h += std::string(", ") + ty_c(I.sig[static_cast<std::size_t>(k)]) + " p" + num(k);
    return h + ")";
  }

  std::string call_args(int idx) {  // the parameters of instance IDX, passed on
    ProtoIR& P = *U.protos[static_cast<std::size_t>(in.insts[static_cast<std::size_t>(idx)].proto)];
    std::string a = "cx";
    for (int k = 0; k < P.nparams; ++k) a += ", p" + num(k);
    return a;
  }

  std::string dispatch_head(Ty r) { return std::string("static ") + ty_c(r) + " nfct_d" + num(static_cast<int>(r)) + "(nfcr_Ctx* cx, int t)"; }

  std::string wrapper_def(int idx) {
    Inst& I = in.insts[static_cast<std::size_t>(idx)];
    std::string s = wrapper_head(idx) + " {\n";
    if (I.ret == Y_V) return s + "nfct_f" + num(idx) + "(" + call_args(idx) + ");\n}\n";
    s += std::string(ty_c(I.ret)) + " r = nfct_f" + num(idx) + "(" + call_args(idx) + ");\n";
    s += "while (cx->tgt) {\nint t = (int)cx->tgt - 1;\ncx->tgt = 0;\nr = nfct_d" + num(static_cast<int>(I.ret)) + "(cx, t);\n}\nreturn r;\n}\n";
    return s;
  }

  std::string dispatch_def(Ty r) {
    std::string s = dispatch_head(r) + " {\nswitch (t) {\n";
    for (std::size_t i = 0; i < in.insts.size(); ++i) {
      if (!in.live[i] || in.insts[i].ret != r) continue;
      Inst& I = in.insts[i];
      std::string args = "cx";
      int off = 0;
      for (Ty k : I.sig) {
        if (k == Y_N) args += ", nfct_fvn(&cx->targ[" + num(off) + "])", off += 2;
        else if (k == Y_F) args += ", cx->targ[" + num(off) + "].d", off += 1;
        else if (k == Y_B) args += ", (int)cx->targ[" + num(off) + "].i", off += 1;
        else args += ", cx->targ[" + num(off) + "].i", off += 1;
      }
      s += "case " + num(static_cast<int>(i)) + ": return nfct_f" + num(static_cast<int>(i)) + "(" + args + ");\n";
    }
    return s + "}\nnfct_bail(cx);\nreturn " + zero(r) + ";\n}\n";
  }

  void for_loop(const IStmt* s) {
    Ty ts = ty(s->exprs[0]), tl = ty(s->exprs[1]);
    Ty tp = s->exprs.size() > 2 ? ty(s->exprs[2]) : Y_I;
    std::vector<IExpr*> hdr(s->exprs.begin(), s->exprs.end());
    std::vector<std::string> o = operands(hdr);
    std::string var = vname(s->vars[0]);
    Ty vt = inst().vty[static_cast<std::size_t>(s->vars[0])];
    std::string id = num(ntmp++);
    std::string i0 = "i" + id, lim = "l" + id, st = "s" + id, cnt = "n" + id, ix = "x" + id;
    cur += "{\n";
    if (ts == Y_I && tp == Y_I) {  // an integer loop
      cur += "nfcr_i64 " + i0 + " = " + o[0] + ";\nnfcr_i64 " + st + " = " + (o.size() > 2 ? o[2] : std::string("1")) + ";\n";
      cur += "nfcr_i64 " + lim + " = 0;\nint go" + id + " = 1;\n";
      cur += "if (" + st + " == 0) nfct_bail(cx);\n";
      if (tl == Y_I) {
        cur += lim + " = " + o[1] + ";\n";
      } else if (tl == Y_N) {  // an integer or a float, as the run goes
        cur += "nfcr_N ln" + id + " = " + o[1] + ";\nif (ln" + id + ".f) { if (!nfcr_forlimit(ln" + id + ".w.d, " + st + ", &" + lim + ")) go" + id + " = 0; } else " + lim + " = ln" + id + ".w.i;\n";
      } else {
        cur += "if (!nfcr_forlimit(" + o[1] + ", " + st + ", &" + lim + ")) go" + id + " = 0;\n";
      }
      cur += "if (go" + id + " && (" + st + " > 0 ? " + i0 + " > " + lim + " : " + i0 + " < " + lim + ")) go" + id + " = 0;\n";
      cur += "if (go" + id + ") {\nnfcr_u64 " + cnt + " = nfcr_forcount(" + i0 + ", " + lim + ", " + st + ");\nnfcr_i64 " + ix + " = " + i0 + ";\nfor (;;) {\n";
      cur += var + " = " + conv(ix, Y_I, vt) + ";\n";
      loop_body(s);
      cur += "if (" + cnt + "-- == 0) break;\n" + ix + " = nfcr_add(" + ix + ", " + st + ");\n}\n}\n";
    } else {  // a float loop
      cur += "double " + ix + " = " + D(o[0], ts) + ";\ndouble " + lim + " = " + D(o[1], tl) + ";\ndouble " + st + " = " +
             (o.size() > 2 ? D(o[2], tp) : std::string("1.0")) + ";\n";
      cur += "if (" + st + " == 0) nfct_bail(cx);\n";
      // like Lua's forprep: only a start beyond the limit skips the loop, so a NaN bound runs the body once
      cur += "for (int f" + id + " = 1; f" + id + " ? !(0 < " + st + " ? " + lim + " < " + ix + " : " + ix + " < " + lim + ") : (0 < " + st + " ? " + ix + " <= " + lim +
             " : " + lim + " <= " + ix + "); " + ix + " += " + st + ", f" + id + " = 0) {\n";
      cur += var + " = " + conv(ix, Y_F, vt) + ";\n";
      loop_body(s);
      cur += "}\n";
    }
    cur += "}\n";
  }

  // The loop of a unit for on-stack replacement, from the state the interpreter hands over: the next value of the loop variable and
  // what remains of the count (an integer loop: E0, E1, E2 are the variable, the iterations after this one and the step), or
  // (a float loop) the variable, the limit and the step. The test of a float loop comes first, as in the interpreter's.
  void osr_for(const IStmt* s) {
    Ty vt = inst().vty[static_cast<std::size_t>(s->vars[0])];
    std::string var = vname(s->vars[0]);
    if (s->osr == 2) {
      std::string at = num(2 * proto().nparams), at1 = num(2 * proto().nparams + 1);
      cur += "{\nnfcr_i64 ox = e0;\nnfcr_u64 oc = e1;\nnfcr_i64 os = e2;\nfor (;;) {\n";
      checkpoint("o[" + at + "].i = ox;\no[" + at1 + "].i = (nfcr_i64)oc;\n");  // the iteration about to run, and how many follow it
      cur += var + " = " + conv("ox", Y_I, vt) + ";\n";
      loop_body(s);
      cur += "if (oc-- == 0) break;\nox = nfcr_add(ox, os);\n}\n}\n";
    } else {
      cur += "{\ndouble ox = e0;\ndouble ol = e1;\ndouble os = e2;\nfor (; os > 0 ? ox <= ol : ol <= ox; ox += os) {\n";
      checkpoint("o[" + num(2 * proto().nparams) + "].d = ox;\n");
      cur += var + " = " + conv("ox", Y_F, vt) + ";\n";
      loop_body(s);
      cur += "}\n}\n";
    }
  }

  bool is_osr() { return U.protos[0]->osr; }

  // The first function of a unit for on-stack replacement: the live locals come in as parameters, the loop runs, and their values go
  // out through O (a word each, and a second one with the kind of an N). It returns nothing and has no `return`, so there is no
  // depth to count: the running function's frame is the interpreter's.
  std::string head_osr() {
    Inst& I = in.insts[0];
    ProtoIR& P = *U.protos[0];
    std::string h = "static int nfct_f0(nfcr_Ctx* cx";
    for (int k = 0; k < P.nparams; ++k) h += std::string(", ") + ty_c(I.sig[static_cast<std::size_t>(k)]) + " p" + num(k);
    if (U.osr_style == TierLoopState::FOR_INT) h += ", nfcr_i64 e0, nfcr_u64 e1, nfcr_i64 e2";
    else if (U.osr_style == TierLoopState::FOR_FLT) h += ", double e0, double e1, double e2";
    return h + ", nfcr_W* o)";
  }

  // The values of the live locals go out through O (the engine stores them in the frame, or in the cells that closures share: a
  // `return` writes them too, since a closure may outlive the frame).
  void writeback() {
    Inst& I = inst();
    ProtoIR& P = proto();
    for (int k = 0; k < P.nparams; ++k) {
      int v = P.pvars[static_cast<std::size_t>(k)];
      Ty t = I.vty[static_cast<std::size_t>(v)];
      std::string o = "o[" + num(2 * k) + "]";
      if (t == Y_N) cur += o + " = " + vname(v) + ".w;\no[" + num(2 * k + 1) + "].i = " + vname(v) + ".f;\n";
      else if (t == Y_F) cur += o + ".d = " + vname(v) + ";\n";
      else cur += o + ".i = " + vname(v) + ";\n";
    }
  }

  std::string function_osr() {
    inst_idx = 0;
    Inst& I = inst();
    ProtoIR& P = proto();
    cur.clear();
    ntmp = 0;
    cur += enter();
    std::vector<int> pidx(static_cast<std::size_t>(P.nvars), -1);
    for (int k = 0; k < P.nparams; ++k) pidx[static_cast<std::size_t>(P.pvars[static_cast<std::size_t>(k)])] = k;
    for (int v = 0; v < P.nvars; ++v) {
      Ty t = I.vty[static_cast<std::size_t>(v)];
      int k = pidx[static_cast<std::size_t>(v)];
      std::string init = k >= 0 ? conv("p" + num(k), I.sig[static_cast<std::size_t>(k)], t) : zero(t);
      cur += std::string(ty_c(t)) + " " + vname(v) + " = " + init + ";\n";
    }
    if (P.has_math) cur += "if (cx->depth >= cx->maxd) nfct_bail(cx);\n";  // as in function()
    stmt(P.body);
    writeback();
    return head_osr() + " {\n" + cur + leave() + "return 0;\n}\n";
  }

  std::string trampoline_osr() {
    Inst& I = in.insts[0];
    ProtoIR& P = *U.protos[0];
    std::string call = "nfct_f0(cx";
    for (int k = 0; k < P.nparams; ++k) {
      Ty t = I.sig[static_cast<std::size_t>(k)];
      call += ", " + std::string(t == Y_F ? "a[" + num(k) + "].d" : t == Y_B ? "(int)a[" + num(k) + "].i" : "a[" + num(k) + "].i");
    }
    std::string n0 = num(P.nparams), n1 = num(P.nparams + 1), n2 = num(P.nparams + 2);
    if (U.osr_style == TierLoopState::FOR_INT) call += ", a[" + n0 + "].i, (nfcr_u64)a[" + n1 + "].i, a[" + n2 + "].i";
    else if (U.osr_style == TierLoopState::FOR_FLT) call += ", a[" + n0 + "].d, a[" + n1 + "].d, a[" + n2 + "].d";
    call += ", r)";
    return "extern \"C\" int nfcast_tier_run(nfcr_Ctx* cx, const nfcr_W* a, nfcr_W* r) {\n  jmp_buf jb;\n  cx->jb = &jb;\n  if (setjmp(jb)) " + bail_ret() + "\n  return " +
           call + " ? 2 : 0;\n}\n";
  }

  std::string head(int idx) {
    if (idx == 0 && is_osr()) return head_osr();
    Inst& I = in.insts[static_cast<std::size_t>(idx)];
    ProtoIR& P = *U.protos[static_cast<std::size_t>(I.proto)];
    std::string h = std::string("static ") + ty_c(I.ret) + " nfct_f" + num(idx) + "(nfcr_Ctx* cx";
    for (int k = 0; k < P.nparams; ++k) h += std::string(", ") + ty_c(I.sig[static_cast<std::size_t>(k)]) + " p" + num(k);
    return h + ")";
  }

  std::string function(int idx) {
    if (idx == 0 && is_osr()) return function_osr();
    inst_idx = idx;
    Inst& I = inst();
    ProtoIR& P = proto();
    cur.clear();
    ntmp = 0;
    cur += enter();
    for (int v = 0; v < P.nvars; ++v) {
      Ty t = I.vty[static_cast<std::size_t>(v)];
      std::string init = v < P.nparams ? conv("p" + num(v), I.sig[static_cast<std::size_t>(v)], t) : zero(t);  // a parameter that is assigned a float is an N
      cur += std::string(ty_c(t)) + " " + vname(v) + " = " + init + ";\n";
    }
    cur += "if (cx->depth >= cx->maxd) nfct_bail(cx);\n++cx->depth;\n";
    // A math function is a native call in the interpreter, which reports a stack overflow at the depth limit: left to it.
    if (P.has_math) cur += "if (cx->depth >= cx->maxd) nfct_bail(cx);\n";
    std::size_t top = cur.size();  // after the depth is counted: a self tail call starts the body again without counting it
    top_used = false;
    tick(P.entry_site);
    emit_block(P.body);
    if (top_used) cur.insert(top, "nfct_top:;\n");
    if (can_complete(P.body)) cur += leave() + "--cx->depth;\n";
    else if (I.ret != Y_V) cur += leave() + "return " + zero(I.ret) + ";\n";
    return head(idx) + " {\n" + cur + "}\n";
  }

  std::string trampoline() {
    if (is_osr()) return trampoline_osr();
    Inst& I = in.insts[0];
    ProtoIR& P = *U.protos[static_cast<std::size_t>(I.proto)];
    std::string call = "nfct_c0(cx";
    for (int k = 0; k < P.nparams; ++k) {
      Ty t = I.sig[static_cast<std::size_t>(k)];
      call += ", " + std::string(t == Y_F ? "a[" + num(k) + "].d" : t == Y_B ? "(int)a[" + num(k) + "].i" : "a[" + num(k) + "].i");
    }
    call += ")";
    std::string s = "extern \"C\" int nfcast_tier_run(nfcr_Ctx* cx, const nfcr_W* a, nfcr_W* r) {\n  jmp_buf jb;\n  cx->jb = &jb;\n  if (setjmp(jb)) " + bail_ret() + "\n";
    if (I.ret == Y_V) s += "  " + call + ";\n";
    else if (I.ret == Y_N) s += "  { nfcr_N rn = " + call + "; *r = rn.w; cx->rtag = rn.f; }\n";
    else if (I.ret == Y_F) s += "  r->d = " + call + ";\n";
    else s += "  r->i = " + call + ";\n";
    return s + "  return 0;\n}\n";
  }

  std::string source(const std::string& rt_text) {
    std::string out = kPreamble;
    out += rt_text;
    out += "\n";
    out += kPostRt;
    if (prof) out += kProfRt;
    std::string bodies;
    for (std::size_t i = 0; i < in.insts.size(); ++i)
      if (in.live[i]) bodies += function(static_cast<int>(i));
    for (std::size_t i = 0; i < in.insts.size(); ++i)
      if (in.live[i]) out += head(static_cast<int>(i)) + ";\n";
    // the calls are made through nfct_cN: the wrappers of a unit with tail jumps, else the instances themselves
    std::vector<Ty> rets;
    for (std::size_t i = 0; i < in.insts.size(); ++i) {
      if (!in.live[i]) continue;
      Ty r = in.insts[i].ret;
      if (r != Y_V && std::find(rets.begin(), rets.end(), r) == rets.end()) rets.push_back(r);
    }
    for (std::size_t i = 0; i < in.insts.size(); ++i) {
      if (!in.live[i]) continue;
      if (jumps) out += wrapper_head(static_cast<int>(i)) + ";\n";
      else out += "#define nfct_c" + num(static_cast<int>(i)) + " nfct_f" + num(static_cast<int>(i)) + "\n";
    }
    if (jumps)
      for (Ty r : rets) out += dispatch_head(r) + ";\n";
    for (const std::pair<const std::string, std::string>& h : nhelpers) out += h.second;
    out += bodies;
    if (jumps) {
      for (std::size_t i = 0; i < in.insts.size(); ++i)
        if (in.live[i]) out += wrapper_def(static_cast<int>(i));
      for (Ty r : rets) out += dispatch_def(r);
    }
    out += trampoline();
    return out;
  }
};

// The second writer of the lowered form: the unit as IL (TierOptions::Il).
#include "nfcast_tier_il.hpp"

// ================================================================================================================================
// building, caching and loading
// ================================================================================================================================
bool has_slash(const std::string& s) { return s.find('/') != std::string::npos; }

std::string dir_of(const std::string& p) {
  std::size_t s = p.rfind('/');
  return s == std::string::npos ? "." : p.substr(0, s);
}

// Finds the driver, the cache directory and the text of nfcast_tier_rt.h, once.
void resolve(TierState* T) {
  if (T->resolved) return;
  T->resolved = true;
  T->driver = T->opt.driver.empty() ? bld::default_driver(__FILE__) : T->opt.driver;
  T->cache = T->opt.cache_dir.empty() ? bld::default_cache_dir("NFCAST_TIER_CACHE", "nfcast-tier-cache") : T->opt.cache_dir;
  std::string err = bld::ensure_cache_dir(T->cache);
  T->cache_ok = err.empty();
  if (!T->cache_ok) note(T, "%s", err);
  std::vector<std::string> cands;
  if (!T->opt.rt_dir.empty()) cands.push_back(T->opt.rt_dir);
  if (const char* e = std::getenv("NFCAST_TIER_RT")) cands.push_back(e);
  cands.push_back(dir_of(__FILE__));
  cands.push_back(bld::repo_root_of(__FILE__) + "/lib/ast");
  // The profiler runtime, by an absolute path: the compiles run from other directories, and __FILE__ may be relative to the build.
  for (const std::string& c : {dir_of(T->driver) + "/lib/prof", bld::repo_root_of(__FILE__) + "/lib/prof"}) {
    char abs[PATH_MAX];
    if (::realpath(c.c_str(), abs) && bld::file_exists(std::string(abs) + "/nfcxx_prof.c")) {
      T->prof_dir = abs;
      break;
    }
  }
  if (has_slash(T->driver)) cands.push_back(dir_of(T->driver) + "/lib/ast");
  for (const std::string& c : cands) {
    std::string t = bld::read_file(c + "/nfcast_tier_rt.h");
    if (!t.empty()) {
      T->rt_text = t;
      T->rt_dir = c;
      T->rt_ok = true;
      break;
    }
  }
  if (!T->rt_ok) note(T, "cannot find nfcast_tier_rt.h (set TierOptions::rt_dir or NFCAST_TIER_RT)%s", std::string());
  // The pathb-jit route's child: Path B's compiler of the driver's checkout, run as the driver runs it (without RubyGems, which its
  // scripts do not use, and with the driver's cache of compiled Ruby when the checkout has it).
  T->pathb_cc.clear();
  if (T->opt.route != TierOptions::SharedObject && T->opt.direct && has_slash(T->driver)) {
    std::string scripts = dir_of(T->driver) + "/scripts";
    if (bld::file_exists(scripts + "/pathb-cc.rb", X_OK)) {
      T->pathb_cc = scripts + "/pathb-cc.rb";
      T->pathb_rubyopt = "RUBYOPT=--disable=gems";
      char abs[PATH_MAX];
      std::string iseq = scripts + "/nfcxx-iseq-cache.rb";
      if (::realpath(iseq.c_str(), abs) && !std::strpbrk(abs, " \t\n")) T->pathb_rubyopt += std::string(" -r") + abs;
    }
  }
}

long now_us() {
  struct timespec ts;
  ::clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<long>(ts.tv_sec) * 1000000 + ts.tv_nsec / 1000;
}

// The time since T0 (now_us) in milliseconds, with one decimal, for the notes.
std::string ms_since(long t0) {
  char b[32];
  std::snprintf(b, sizeof b, "%.1f", static_cast<double>(now_us() - t0) / 1000.0);
  return b;
}

bool is_il(const std::string& path) { return path.size() > 4 && path.compare(path.size() - 4, 4, ".ssa") == 0; }

// pathb-jit's entry points for T (TierOptions::Jit), loaded at the first use; null, with a note, when the library cannot be loaded.
const pjit::Api* jit_api(TierState* T) {
  if (T->qapi_tried) return T->qapi;
  T->qapi_tried = true;
  std::string lib = T->opt.jit_lib;
  if (lib.empty()) {
    const char* e = std::getenv("NFCAST_TIER_JIT_LIB");
    std::string by_driver = has_slash(T->driver) ? dir_of(T->driver) + "/build/pathb-jit/libpathb-jit.so" : std::string();
    lib = e && *e ? std::string(e) : !std::getenv("NFCEVAL_JIT_LIB") && !by_driver.empty() && bld::file_exists(by_driver) ? by_driver : pjit::default_lib(__FILE__);
  }
  std::string err;
  {
    pjit::Locked l;
    T->qapi = pjit::api(lib, &err);
  }
  if (!T->qapi) {
    note(T, "no pathb-jit, the units are shared objects: %s", err);
    return nullptr;
  }
  T->qcode = T->cache + "/jit";
  err = bld::ensure_cache_dir(T->qcode);
  if (!err.empty()) {
    note(T, "no pathb-jit code cache: %s", err);
    T->qcode.clear();
  }
  return T->qapi;
}

// The pathb-jit route's load: the IL in V->so compiled in this process (or its code taken from pathb-jit's cache), every function at once.
bool load_il(State& S, Version* v, std::string* err) {
  TierState* T = S.tier;
  const pjit::Api* a = jit_api(T);
  if (!a) {
    *err = "pathb-jit is not available";
    return false;
  }
  std::string il = bld::read_file(v->so);
  if (il.empty() || il.compare(0, 4, "\x7f" "ELF") == 0) {  // an object: the driver fell back to another back end
    *err = v->so + " is not QBE IL (Path B refused the unit)";
    return false;
  }
  long t0 = now_us();
  void* q = a->make();  // (a context is its own: no lock)
  if (!q) {
    *err = "pathb-jit: no memory";
    return false;
  }
  if (!T->qcode.empty()) a->cache(q, T->qcode.c_str());  // refused: the unit is compiled without it
  if (a->add_il(q, v->so.c_str(), il.data(), il.size()) != 0 || a->link(q) != 0) {
    *err = std::string("pathb-jit: ") + a->error(q);
    a->release(q);
    return false;
  }
  void* e = a->sym(q, "nfcast_tier_run");
  if (!e) {
    *err = "pathb-jit: " + v->so + " has no nfcast_tier_run";
    a->release(q);
    return false;
  }
  a->init(q);  // the generated code has no constructors; if it gets one, it runs as a dlopen would run it
  v->qctx = q;
  v->run = reinterpret_cast<RunFn>(e);
  ++S.stats.tier_jit;
  if (T->debug) {
    int cached = 0;
    std::size_t n = a->functions(q, &cached);
    note(T, "pathb-jit: %s ms in this process (%s)", ms_since(t0), std::to_string(il.size()) + " bytes of IL, " + std::to_string(n) + (cached ? " functions from its cache" : " functions compiled"));
  }
  return true;
}

void fail_version(State& S, Version* v, const std::string& why) {
  v->st = Version::Failed;
  v->why = why;
  if (v->owner) return note(S.tier, "no shared object to upgrade to: %s", why);  // pathb-jit's code goes on running
  ++S.stats.tier_failed;
  note(S.tier, "compile failed: %s", why);
}

// Loads the shared object of V, or compiles its IL (the pathb-jit route); false (with ERR set) when it cannot be loaded.
bool install(State& S, Version* v, bool from_cache, std::string* err) {
  if (is_il(v->so)) {
    if (!load_il(S, v, err)) return false;
  } else {
    void* sym = nullptr;
    void* h = bld::open_so(v->so, "nfcast_tier_run", &sym, err);
    if (!h) return false;
    v->handle = h;
    v->run = reinterpret_cast<RunFn>(sym);
  }
  v->st = Version::Ready;
  if (v->owner) {  // TierOptions::upgrade: the calls from now on run the shared object's code
    v->owner->run = v->run;
    ++S.stats.tier_jit_upgrades;
    if (S.tier->debug) note(S.tier, "upgraded to %s (%s ms)", v->so, ms_since(v->t0));
    return true;
  }
  ++S.stats.tier_compiled;
  if (from_cache) ++S.stats.tier_cache_hits;
  if (v->mkey && S.tier->opt.share) S.tier->shared.emplace(v->mkey, v->so);
  if (S.tier->debug)  // with the time since the build was asked for: the latency of the tier
    note(S.tier, from_cache ? "loaded %s from the cache (%s ms)" : "compiled %s (%s ms)", v->so, ms_since(v->t0));
  return true;
}

void start_so_build(State& S, Version* v, const std::string& src);

// TierOptions::upgrade: V runs pathb-jit's code; its shared object is built in the background, in both modes.
void start_upgrade(State& S, Version* v, const std::string& src) {
  if (!S.tier->opt.upgrade || S.tier->opt.share) return;
  v->up.reset(new Version());
  v->up->owner = v;
  v->up->t0 = now_us();
  start_so_build(S, v->up.get(), src);
}

// The child of the pathb-jit route has ended. Its IL is compiled here; if there is none, or pathb-jit refuses it, the unit is built again
// as a shared object, and when the refusal is of the unit (not of this run) a file next to the cache entry says so, so that
// the next process does not try.
void finish_il(State& S, Version* v) {
  TierState* T = S.tier;
  bool ok = v->child.status == 0 && bld::file_exists(v->tmp);
  bool refused = v->child.status == 3;  // Path B's status for a unit it does not take
  std::string out = bld::read_file(v->log);
  ::unlink(v->log.c_str());
  std::string base = v->so.substr(0, v->so.size() - 4);
  std::string why = ok ? std::string() : bld::failure_reason(v->child.status, T->driver, T->opt.timeout) + (out.empty() ? "" : ": " + out.substr(0, 300));
  if (ok && bld::read_file(v->tmp).compare(0, 4, "\x7f" "ELF") == 0) {
    ok = false;
    refused = true;
    why = "the driver wrote an object, not QBE IL (Path B refused the unit)";
  }
  if (ok && ::rename(v->tmp.c_str(), v->so.c_str()) != 0) {
    ok = false;
    why = std::string("cannot install ") + v->so + ": " + std::strerror(errno);
  }
  if (ok) {
    ::rename(v->cpp.c_str(), (base + ".cpp").c_str());  // the source stays next to the IL, for a look
    std::string err;
    if (install(S, v, false, &err)) {
      std::string src;
      src.swap(v->src);
      v->il = false;
      return start_upgrade(S, v, src);
    }
    ::unlink(v->so.c_str());
    refused = true;
    why = err;
  }
  ::unlink(v->tmp.c_str());
  ::unlink(v->cpp.c_str());
  note(T, "no code from pathb-jit for %s (%s), building a shared object", base, why);
  if (refused) bld::write_file(base + ".noil", why + "\n");
  ++S.stats.tier_jit_fallbacks;
  std::string src;
  src.swap(v->src);
  v->il = false;
  v->spawned = false;
  v->child = bld::Child();
  start_so_build(S, v, src);
}

// The child has ended: look at what it made.
void finish(State& S, Version* v) {
  if (v->il) return finish_il(S, v);
  bool ok = v->child.status == 0 && bld::file_exists(v->tmp);
  std::string out = bld::read_file(v->log);
  ::unlink(v->log.c_str());
  std::string kept = v->so.substr(0, v->so.size() - 3) + (ok ? ".cpp" : ".failed.cpp");  // the source stays next to the code, for a look
  ::rename(v->cpp.c_str(), kept.c_str());
  if (!ok) {
    ::unlink(v->tmp.c_str());
    std::string why = bld::failure_reason(v->child.status, S.tier->driver, S.tier->opt.timeout);
    if (!out.empty()) why += ": " + out.substr(0, 300);
    fail_version(S, v, why);
    return;
  }
  if (::rename(v->tmp.c_str(), v->so.c_str()) != 0) {
    ::unlink(v->tmp.c_str());
    fail_version(S, v, std::string("cannot install ") + v->so + ": " + std::strerror(errno));
    return;
  }
  std::string err;
  if (!install(S, v, false, &err)) fail_version(S, v, err);
}

// Starts the driver for V (its source is written already); in Sync mode waits for it.
void launch(State& S, Version* v) {
  TierState* T = S.tier;
  std::vector<std::string> args, env;
  if (v->il && !T->pathb_cc.empty()) {  // the pathb-jit route: Path B's compiler writes the unit's IL (NFCXX_PATHB_IL)
    args.push_back(T->pathb_cc);
    // With Path B's IR passes (its inliner above all): tools/pathb-cg inlines nothing, and without them the small functions of
    // nfcast_tier_rt.h stay calls, which made the loops three times slower (docs/notes/ast.md, "In process through pathb-jit").
    env.push_back(T->pathb_rubyopt);
    env.push_back("NFCXX_PATHB_IL=1");
  } else if (v->il) {  // or the driver does, when the compiler is not next to it
    args.push_back(T->driver);
    args.push_back("-c");
    env.push_back("NFCXX_BACKEND=pathb");
    env.push_back("NFCXX_PATHB_IL=1");
  } else {
    args.push_back(T->driver);
    args.push_back("-shared");
  }
  args.push_back(v->cpp);
  if (T->opt.profile) {  // the gcc back end, as --profile needs; the runtime is the shared object build_prof_lib made (it has the
                         // allocation wrappers, defined under their plain names, and no -finstrument-functions hooks, which would add a
                         // second enter and exit for every call). No --wrap: a shared object takes the plain names (nfcxx_alloc.c)
    args.push_back("--backend=gcc");
    args.push_back(T->prof_lib);
    args.push_back("-Wl,-rpath," + dir_of(T->prof_lib));  // where the loader finds the runtime when the process has not loaded it yet
  }
  args.push_back("-o");
  args.push_back(v->tmp);
  ++S.stats.tier_compiles;
  note(T, "compiling %s", v->cpp);
  v->spawned = true;
  // A host that ignores SIGCHLD (Python, Go, a daemon) passes SIG_IGN on to the driver across exec, and the driver's own steps
  // (its Ruby scripts wait for the compilers) then fail: their status is lost and the driver exits 0 with no output. So the child
  // gets the default disposition; the host's own is put back as soon as the fork is done (the child has its copy by then).
  void (*host_chld)(int) = std::signal(SIGCHLD, SIG_DFL);
  bool started = bld::spawn(v->child, args, v->log, env.empty() ? nullptr : &env);
  std::signal(SIGCHLD, host_chld);
  if (!started) {
    v->spawned = false;
    v->il = false;
    ::unlink(v->cpp.c_str());
    return fail_version(S, v, "cannot start the driver");
  }
  if (T->opt.mode == TierOptions::Sync && !v->owner) {
    bld::wait(v->child, true, T->opt.timeout);
    finish(S, v);
  } else {
    v->T = T;
    T->pending.push_back(v);
  }
}

// Looks at the compiles that are running and installs the ones that ended; starts queued ones in their place.
void poll_pending(State& S) {
  TierState* T = S.tier;
  for (std::size_t i = 0; i < T->pending.size();) {
    Version* v = T->pending[i];
    if (!bld::wait(v->child, false, T->opt.timeout)) {
      ++i;
      continue;
    }
    T->pending.erase(T->pending.begin() + static_cast<long>(i));
    finish(S, v);
  }
  while (!T->queued.empty() && T->pending.size() < (T->opt.jobs ? T->opt.jobs : 1u)) {
    Version* v = T->queued.front();
    T->queued.erase(T->queued.begin());
    launch(S, v);
  }
}

// TierOptions::profile: the profiler runtime as one shared object, libnfcxx_prof.so, in the cache. Each profiled object depends on
// it (DT_NEEDED, with its directory in the RUNPATH), so the dynamic loader maps it once per process and every object's hooks bind
// to that one copy: one set of buffers, one file, one constructor (which opens NFCXX_PROFILE). The other ways were worse: a copy
// linked into each object gives each its own state (the last object to load truncates the file and the hooks of the others write
// to their own buffers), and an RTLD_GLOBAL copy would put every exported name of every object in the global scope. The host does
// not link lib/prof, and objects are still dlopen'd RTLD_LOCAL. The file is named by the driver, the back end and the sources, so a
// changed runtime is built again.
bool build_prof_lib(TierState* T, std::string* err) {
  std::vector<std::string> srcs;
  std::string k = "nfcxx-prof-so\n//driver:" + T->driver;
  const char* be = std::getenv("NFCXX_BACKEND");
  k += std::string("\n//backend:") + (be ? be : "");
  // the link: nfcxx_alloc.c defines malloc and friends under their plain names, with no --wrap. A runtime built the other way
  // (with --wrap, which does not load) is in the cache under the same sources, so the key names the link.
  k += "\n//link:plain-alloc-names";
  for (const char* f : {"nfcxx_prof.c", "nfcxx_machine.c", "nfcxx_alloc.c"}) {
    srcs.push_back(T->prof_dir + "/" + f);
    k += "\n//src:" + bld::read_file(srcs.back());
  }
  std::string dir = T->cache + "/prof-" + bld::hash_hex(k);
  T->prof_lib = dir + "/libnfcxx_prof.so";
  if (bld::file_exists(T->prof_lib)) return true;
  ::mkdir(dir.c_str(), 0700);  // it may exist already; the build below decides
  // Built under a name with this pid and renamed into place: another process may be building the same runtime at the same time.
  std::string pid = std::to_string(static_cast<long>(::getpid()));
  std::string tmp = dir + "/libnfcxx_prof." + pid + ".so";
  std::string log = dir + "/build." + pid + ".log";
  std::vector<std::string> args;
  args.push_back(T->driver);
  args.push_back("-shared");
  args.insert(args.end(), srcs.begin(), srcs.end());
  args.push_back("--backend=gcc");  // as --profile needs (the runtime is the same one --profile links in)
  args.push_back("-Wl,-soname,libnfcxx_prof.so");  // the objects name it by this (DT_NEEDED), so the loader finds the one loaded
  args.push_back("-o");
  args.push_back(tmp);
  int status = -1;
  std::string out = bld::run_driver(args, log, T->opt.timeout, status);
  ::unlink(log.c_str());
  if (status != 0 || !bld::file_exists(tmp)) {
    ::unlink(tmp.c_str());
    *err = "cannot build the profiler runtime: " + bld::failure_reason(status, T->driver, T->opt.timeout);
    if (!out.empty()) *err += ": " + out.substr(0, 300);
    return false;
  }
  if (::rename(tmp.c_str(), T->prof_lib.c_str()) != 0) {
    ::unlink(tmp.c_str());
    *err = std::string("cannot install ") + T->prof_lib + ": " + std::strerror(errno);
    return false;
  }
  return true;
}

// The JIT samples chunk (export_jit_samples, below): the runtime's __nfcxx_prof_chunk, once prof_bind has loaded it.
void (*g_prof_chunk)(std::uint32_t, const void*, std::uint32_t) = nullptr;
void export_jit_samples();

// TierOptions::profile with the JIT (docs/notes/profiler.md, "nfcast JIT"): a loop's machine code has no C to call the runtime, so
// the host calls it around each run of the code (jit_enter), with the loop as the site. The host does not link lib/prof: it uses the
// runtime a compiled unit has loaded already (found by soname), else loads the shared object the units depend on (build_prof_lib).
// The loader knows it by its soname afterwards, so a unit loaded later binds to this copy: one runtime, one file, either way. The handle is
// never closed (the runtime writes the file at exit). False, with a note, when the runtime cannot be built or loaded: the loops then
// run unprofiled.
bool prof_bind(TierState* T) {
  if (T->prof_tried) return T->prof_enter != nullptr;
  T->prof_tried = true;
  resolve(T);
  std::string err;
  if (T->prof_dir.empty()) {
    err = "cannot find lib/prof (the profiler runtime)";
  } else if (T->prof_lib.empty() && !build_prof_lib(T, &err)) {
    // ERR says why
  } else {
    void* enter = nullptr;
    // A runtime already loaded (by a compiled unit, through its DT_NEEDED) is the one to use, found by its soname: a unit from the
    // cache may have been linked against an older build of the runtime in another directory, and a dlopen of T->prof_lib by its path
    // would then load a second copy, whose constructor truncates the file and whose writes interleave with the first's.
    void* h = ::dlopen("libnfcxx_prof.so", RTLD_NOW | RTLD_NOLOAD);
    if (h) {
      enter = ::dlsym(h, "__nfcxx_prof_enter");
      if (!enter) err = "the loaded libnfcxx_prof.so has no __nfcxx_prof_enter";
    } else {
      h = bld::open_so(T->prof_lib, "__nfcxx_prof_enter", &enter, &err);
    }
    if (h && enter) {
      void* exit = ::dlsym(h, "__nfcxx_prof_exit");
      void* name = ::dlsym(h, "__nfcxx_prof_name");
      if (exit) {
        T->prof_enter = reinterpret_cast<void (*)(std::uint32_t)>(enter);
        T->prof_exit = reinterpret_cast<void (*)(std::uint32_t)>(exit);
        T->prof_name = reinterpret_cast<void (*)(std::uint32_t, const char*)>(name);  // null in a runtime from before it existed
        g_prof_chunk = reinterpret_cast<void (*)(std::uint32_t, const void*, std::uint32_t)>(::dlsym(h, "__nfcxx_prof_chunk"));
        if (g_prof_chunk) std::atexit(export_jit_samples);
      } else {
        err = T->prof_lib + " has no __nfcxx_prof_exit";
      }
    }
  }
  if (!err.empty()) note(T, "the JIT's loops are not profiled: %s", err);
  return T->prof_enter != nullptr;
}

// The site of a JIT loop in the profile: a 32-bit FNV-1a hash of its symbol (jit::Code::symbol), so the loop at one line of one chunk
// keeps its site when it is compiled again. A function of the tier hashes its serial instead (site_of), and the two are not told
// apart if their hashes meet.
std::uint32_t jit_site(const std::string& name) {
  std::uint32_t h = 2166136261u;
  for (unsigned char c : name) {
    h ^= c;
    h *= 16777619u;
  }
  return h;
}

// The JIT's instruction samples in the profile (docs/notes/profile-format.md, "JIT instruction samples"): with the profile and the
// sampler both on (NFCAST_TIER_PROFILE and NFCAST_JIT_PROFILE or --jit-profile), the sampler's loops are written at exit as one chunk
// with tid 0xFFFFFFFB, which prof2sql stores in jit_regions and jit_insns. Registered with atexit after the runtime is loaded, so it
// runs before the runtime's own exit handler, which closes the file.

template <class T>
void put(std::string& b, T v) {
  b.append(reinterpret_cast<const char*>(&v), sizeof v);
}

void export_jit_samples() {
  if (!g_prof_chunk) return;
  jit::prof::Totals t = jit::prof::totals();
  std::string body;
  std::uint32_t n = 0;
  jit::prof::for_each_profile([&](const jit::prof::RegionProfile& r) {
    ++n;
    put<std::uint32_t>(body, jit_site(r.symbol));
    put<std::uint32_t>(body, r.seq);
    put<std::uint32_t>(body, r.freed ? 1u : 0u);
    put<std::uint32_t>(body, static_cast<std::uint32_t>(r.bytes.size()));
    put<std::uint32_t>(body, static_cast<std::uint32_t>(r.insns.size()));
    put<std::uint32_t>(body, static_cast<std::uint32_t>(r.symbol.size()));
    put<std::uint32_t>(body, static_cast<std::uint32_t>(r.name.size()));
    put<std::uint64_t>(body, r.samples);
    body += r.symbol;
    body += r.name;
    body.append(reinterpret_cast<const char*>(r.bytes.data()), r.bytes.size());
    for (const jit::prof::Insn& i : r.insns) {
      put<std::uint32_t>(body, i.offset);
      put<std::uint32_t>(body, i.length);
      put<std::int32_t>(body, static_cast<std::int32_t>(i.line));
      put<std::uint32_t>(body, static_cast<std::uint32_t>(i.samples));
    }
  });
  if (n == 0 && t.total == 0) return;  // the sampler was off: nothing to say
  std::string chunk;
  put<std::uint32_t>(chunk, 1);  // the layout of this chunk
  put<std::uint32_t>(chunk, n);
  put<std::uint64_t>(chunk, t.total);
  put<std::uint64_t>(chunk, t.in_jit);
  chunk += body;
  g_prof_chunk(0xFFFFFFFBu, chunk.data(), static_cast<std::uint32_t>(chunk.size()));
}

// Queues or starts the child that builds V (its source is written).
void enqueue(State& S, Version* v) {
  TierState* T = S.tier;
  if ((T->opt.mode == TierOptions::Async || v->owner) && T->pending.size() >= (T->opt.jobs ? T->opt.jobs : 1u)) {
    v->T = T;
    T->queued.push_back(v);
    return;
  }
  launch(S, v);
}

// The cache entry of the shared-object route for SRC, without its suffix.
std::string so_base(TierState* T, const std::string& src) {
  std::string k = src;
  k += "\n//driver:" + T->driver;
  const char* be = std::getenv("NFCXX_BACKEND");
  k += std::string("\n//backend:") + (be ? be : "");
  // Instrumented code (and its link) never shares an entry with plain code; and the runtime it links against is part of the key (its
  // path names a hash of its sources, build_prof_lib), so a unit is not taken from the cache with a RUNPATH to an older runtime.
  if (T->opt.profile) k += "\n//profile:gcc+prof-so:" + T->prof_lib;
  if (tier_counts()) k += "\n//counts";  // nor does code that counts, even a unit without a site, whose text is the plain one
  return T->cache + "/nfcast-tier-" + bld::hash_hex(k);
}

// The pathb-jit route (TierOptions::Jit): the build of V from SRC as QBE IL that pathb-jit compiles in this process; from the cache if
// the IL is there (pathb-jit has its own cache of the machine code, T->qcode), else a child writes it. False when the route does not
// take the unit (no pathb-jit, or a unit Path B or pathb-jit refused before): nothing was started.
bool start_il_build(State& S, Version* v, const std::string& src) {
  TierState* T = S.tier;
  if (!jit_api(T)) {
    ++S.stats.tier_jit_fallbacks;
    return false;
  }
  std::string k = src;
  k += "\n//driver:" + T->driver;
  k += "\n//route:jit";  // the IL is always Path B's, whatever NFCXX_BACKEND says
  if (!T->pathb_cc.empty()) k += "\n//child:pathb-cc";
  if (tier_counts()) k += "\n//counts";
  std::string base = T->cache + "/nfcast-tier-" + bld::hash_hex(k);
  if (bld::file_exists(base + ".noil")) {
    ++S.stats.tier_jit_fallbacks;
    return false;
  }
  v->so = base + ".ssa";
  if (v->mkey) {
    std::map<std::uint64_t, std::string>::iterator it = T->shared.find(v->mkey);
    if (it != T->shared.end() && it->second != v->so) ++S.stats.tier_share_conflicts;
  }
  if (bld::file_exists(v->so)) {
    std::string err;
    if (install(S, v, true, &err)) {
      start_upgrade(S, v, src);  // the IL is there and the shared object is not: the process that made the IL ended before its upgrade
      return true;
    }
    note(T, "unusable cache entry %s: %s", v->so, err);
    ::unlink(v->so.c_str());
  }
  std::string pid = std::to_string(static_cast<long>(::getpid())) + "-" + std::to_string(T->build_seq++);
  v->cpp = base + "." + pid + ".cpp";
  v->tmp = base + "." + pid + ".ssa";
  v->log = base + "." + pid + ".log";
  if (!bld::write_file(v->cpp, src)) {
    fail_version(S, v, "cannot write " + v->cpp);
    return true;
  }
  v->il = true;
  v->src = src;
  enqueue(S, v);
  return true;
}

// The IL route (TierOptions::Il): the IL of the unit written here (IlGen) and compiled in this process by pathb-jit, whose code
// cache (T->qcode) serves a later process. Nothing is written to the tier's cache but, with NFCAST_TIER_DEBUG, the IL, for a look.
// False when the route does not take the unit (the writer refuses it, no pathb-jit, IL that pathb-jit refuses): the caller builds
// it from C++ then, on the Jit route.
bool start_il_direct(State& S, Version* v, Unit& U, Infer& in) {
  TierState* T = S.tier;
  if (T->opt.route != TierOptions::Il || T->opt.profile) return false;  // (a profile build is the gcc back end's)
  resolve(T);
  v->t0 = now_us();
  IlGen g(U, in);
  if (S.stats.tier_il >= T->opt.il_max) g.refuse = "TierOptions::il_max units were written";
  std::string il = g.source();
  const pjit::Api* a = il.empty() ? nullptr : jit_api(T);
  std::string why = il.empty() ? g.refuse : a ? std::string() : std::string("pathb-jit is not available");
  void* q = nullptr;
  void* e = nullptr;
  int cached = 0;
  if (why.empty()) {
    long t1 = now_us();
    q = a->make();  // (a context is its own: no lock)
    if (!q) {
      why = "pathb-jit: no memory";
    } else {
      if (!T->qcode.empty()) a->cache(q, T->qcode.c_str());  // refused: the unit is compiled without it
      if (a->add_il(q, "nfcast-tier-il", il.data(), il.size()) != 0 || a->link(q) != 0) why = std::string("pathb-jit: ") + a->error(q);
      else if (!(e = a->sym(q, "nfcast_tier_run"))) why = "pathb-jit: the unit has no nfcast_tier_run";
      if (!why.empty()) a->release(q);
    }
    std::size_t n = why.empty() ? a->functions(q, &cached) : 0;
    if (T->debug) {  // the IL stays in the tier's cache, for a look (also IL that pathb-jit refused)
      std::string took = ms_since(t1), kept = T->cache_ok ? T->cache + "/nfcast-tier-" + bld::hash_hex(il) + ".il.ssa" : std::string();
      if (!kept.empty() && !bld::write_file(kept, il)) kept.clear();
      note(T, "pathb-jit: %s ms in this process (%s)", took, std::to_string(il.size()) + " bytes of IL written by the tier, " + std::to_string(n) + (cached ? " functions from its cache" : " functions compiled") + (kept.empty() ? "" : ", kept as " + kept));
    }
  }
  if (!why.empty()) {
    ++S.stats.tier_il_fallbacks;
    note(T, "no code from the tier's own IL (%s), building from C++", why);
    return false;
  }
  a->init(q);
  v->qctx = q;
  v->run = reinterpret_cast<RunFn>(e);
  v->st = Version::Ready;
  ++S.stats.tier_il;
  ++S.stats.tier_compiled;
  if (cached) ++S.stats.tier_cache_hits;
  else ++S.stats.tier_compiles;  // (a compile, though no process ran)
  if (T->debug) note(T, cached ? "loaded %s from pathb-jit's cache (%s ms)" : "compiled %s (%s ms)", std::string("the tier's IL"), ms_since(v->t0));
  return true;
}

// Starts the build of V from SRC: from the cache if the code is there, else by running the driver (or, on the pathb-jit route, Path
// B's compiler).
void start_build(State& S, Version* v, const std::string& src) {
  TierState* T = S.tier;
  resolve(T);
  v->t0 = now_us();
  if (!T->rt_ok) return fail_version(S, v, "cannot find nfcast_tier_rt.h");
  if (!T->cache_ok) return fail_version(S, v, "no usable cache directory");
  if (T->opt.profile && T->prof_dir.empty()) return fail_version(S, v, "cannot find lib/prof (the profiler runtime)");
  if (T->opt.profile && T->prof_lib.empty()) {  // built before any object that needs it is loaded (a cached one as well)
    std::string err;
    if (!build_prof_lib(T, &err)) return fail_version(S, v, err);
  }
  // A profile build is gcc's and links the profiler runtime: a shared object. With TierOptions::upgrade, so is a unit whose shared
  // object an earlier run left in the cache: loading it is cheaper than pathb-jit's cache and its code is the faster one.
  if (T->opt.route != TierOptions::SharedObject && !T->opt.profile &&
      !(T->opt.upgrade && !T->opt.share && bld::file_exists(so_base(T, src) + ".so")) && start_il_build(S, v, src))
    return;
  start_so_build(S, v, src);
}

// The shared-object route: from the cache if the shared object is there, else `nfcxx -shared`.
void start_so_build(State& S, Version* v, const std::string& src) {
  TierState* T = S.tier;
  std::string base = so_base(T, src);
  v->so = base + ".so";
  if (v->mkey) {  // share == 2: the entry for this hash must be the code just generated
    std::map<std::uint64_t, std::string>::iterator it = T->shared.find(v->mkey);
    if (it != T->shared.end() && it->second != v->so) ++S.stats.tier_share_conflicts;
  }
  if (bld::file_exists(v->so)) {
    std::string err;
    if (install(S, v, true, &err)) return;
    note(T, "unusable cache entry %s", v->so);
    ::unlink(v->so.c_str());  // a damaged file: build it again
  }
  // Every file this process makes has its pid in its name: another process may be building the same code, and a half-written
  // source must never be what a compiler reads.
  // Two functions or loops of one State can have the same code (a chunk loaded twice): the sequence number keeps their files apart.
  std::string pid = std::to_string(static_cast<long>(::getpid())) + "-" + std::to_string(T->build_seq++);
  v->cpp = base + "." + pid + ".cpp";
  v->tmp = base + "." + pid + ".so";
  v->log = base + "." + pid + ".log";
  if (!bld::write_file(v->cpp, src)) return fail_version(S, v, "cannot write " + v->cpp);
  enqueue(S, v);
}

// ================================================================================================================================
// asking for a compile
// ================================================================================================================================
Version* find_version(TierProto* tp, const std::vector<Ty>& sig) {
  for (std::unique_ptr<Version>& v : tp->vers)
    if (v->sig == sig) return v.get();
  return nullptr;
}

UnitMeta make_meta(const Unit& U) {
  UnitMeta m;
  for (std::size_t i = 0; i < U.protos.size(); ++i) {
    const std::unique_ptr<ProtoIR>& p = U.protos[i];
    MProto mp;
    mp.serial = p->serial;
    mp.site = tier_site(p->serial, static_cast<int>(i));
    if (i < U.closures.size() && U.closures[i] && U.closures[i]->proto) {
      const Proto* pr = U.closures[i]->proto;
      std::string fn = pr->name.empty() ? std::string("function") : pr->name;
      if (i == 0 && U.osr_loop)
        mp.pname = "nfcast_tier:" + pr->chunk + ":" + std::to_string(U.osr_loop->line) + ":loop in " + fn;
      else
        mp.pname = "nfcast_tier:" + pr->chunk + ":" + std::to_string(pr->linedefined) + ":" + fn;
    }
    mp.nslots = p->nslots;
    mp.fvbase = p->fvbase;
    for (const FreeVar& f : p->fvs) mp.fvs.push_back(MFree{f.kind, f.idx, f.name, f.ty, f.written, f.ty});
    for (const Dep& d : p->deps) mp.deps.push_back(MDep{d.kind, d.idx, d.name, d.callee, d.cell});
    mp.nats = p->nats;
    mp.maths = p->maths;
    mp.nbase = p->nbase;
    if (tier_counts()) {
      for (const CountSite& c : p->sites) mp.counts.push_back(MProto::Count{c.line, c.pass, nullptr});
      mp.sbase = p->sbase;
      mp.chunk = U.closures[i]->proto->chunk;
      mp.fname = U.closures[i]->proto->name;
    }
    m.protos.push_back(std::move(mp));
  }
  m.nfv = U.nfv;
  if (tier_counts()) m.nsites = U.nsites;
  m.nnat = U.nnat;
  m.max_nslots = U.max_nslots;
  m.stores = U.stores;
  m.lens = U.lens;
  return m;
}

// The types the typing settled on for the free variables, into the meta data the entry guard and the copy-back use.
void set_storage_types(UnitMeta& m, const Unit& U, const Infer& in) {
  for (std::size_t p = 0; p < m.protos.size(); ++p)
    for (std::size_t j = 0; j < m.protos[p].fvs.size(); ++j)
      m.protos[p].fvs[j].sty = in.fvty[static_cast<std::size_t>(U.protos[p]->fvbase) + j];
}

// The function of CL called with arguments of types SIG has been hot: lower it, and build it.
void request(State& S, TierProto* tp, Closure* cl, const std::vector<Ty>& sig) {
  TierState* T = S.tier;
  resolve(T);
  Unit U;
  Fail f;
  if (!build_unit(S, U, cl, f)) {
    tp->reason = f.why;
    if (!tp->counted) {
      tp->counted = true;
      ++S.stats.tier_ineligible;
    }
    ++tp->rejects;
    tp->retry_at = tp->rejects >= kMaxRejects ? 0xffffffffu : tp->calls + T->opt.threshold * (1u << (2 * tp->rejects));
    if (tp->rejects >= kMaxRejects) tp->dead = true;
    note(T, "not a kernel: %s", f.why);
    return;
  }
  tp->reason.clear();
  tp->calls = 0;  // the next version (for other argument types) has to earn its compile by its own calls
  tp->rejects = 0;
  tp->retry_at = 0;
  std::unique_ptr<Version> v(new Version());
  v->sig = sig;
  v->T = nullptr;
  Infer in(U);
  if (!in.run(sig)) {
    v->st = Version::Rejected;
    v->why = in.error;
    if (!tp->counted) {
      tp->counted = true;
      ++S.stats.tier_ineligible;
    }
    note(T, "not a kernel with these argument types: %s", in.error);
    tp->vers.push_back(std::move(v));
    return;
  }
  v->ret = in.insts[0].ret;
  v->meta = make_meta(U);
  set_storage_types(v->meta, U, in);
  if (T->opt.share) {
    v->mkey = merkle_unit(U, sig, v->meta, v->ret, nullptr, T->opt.profile);
    std::map<std::uint64_t, std::string>::iterator it = T->shared.find(v->mkey);
    if (T->opt.share == 1 && it != T->shared.end() && bld::file_exists(it->second)) {  // no code generation, no source hash
      v->so = it->second;
      std::string err;
      Version* hit = v.get();
      tp->vers.push_back(std::move(v));
      if (install(S, hit, true, &err)) {
        ++S.stats.tier_share_hits;
        return;
      }
      hit->so.clear();
      hit->st = Version::Building;
      T->shared.erase(it);
      start_build(S, hit, Gen(U, in, T->opt.profile).source(T->rt_text));
      return;
    }
  }
  Version* raw = v.get();
  tp->vers.push_back(std::move(v));
  if (start_il_direct(S, raw, U, in)) return;
  Gen g(U, in, T->opt.profile);
  start_build(S, raw, g.source(T->rt_text));
}

bool signature(const Value* args, int n, int nparams, std::vector<Ty>& sig) {
  if (n < nparams) return false;
  sig.clear();
  for (int k = 0; k < nparams; ++k) {
    Ty t = ty_of_tag(args[k].t);
    if (t == Y_UNK) return false;
    sig.push_back(t);
  }
  return true;
}

// ================================================================================================================================
// calling
// ================================================================================================================================
// Reads the binding KIND/IDX/NAME as seen from CL (kind 2: the local in slot IDX of the frame FR, in a Cell if CELL).
bool lookup(State& S, Closure* cl, Frame* fr, int kind, int idx, const std::string& name, bool cell, Value* out) {
  if (kind == 3 || kind == 4) {  // the named vararg of the frame: its count, or one of its values (nil past the end)
    if (!fr) return false;
    *out = kind == 3 ? Value::integer(fr->nva) : idx >= 1 && idx <= fr->nva ? fr->va[idx - 1] : Value();
    return true;
  }
  if (kind == 2) {
    if (!fr || idx < 0) return false;
    const Value& sv = fr->base[idx];
    *out = cell ? static_cast<Cell*>(sv.o)->v : sv;
    return true;
  }
  if (kind == 0) {
    if (idx < 0 || static_cast<std::uint32_t>(idx) >= cl->nup || !cl->up[idx]) return false;
    *out = cl->up[idx]->v;
    return true;
  }
  *out = S.globals->get_str(S.str(name));
  return true;
}

// Checks that every function and variable the code was compiled against is still what it assumed, as seen from the closure CL that
// is being called, and collects the values of the free variables. Nothing runs between this check and the end of the compiled
// run, so the answer holds for the whole run. FR is the frame of the running function when the unit is a loop of it; EXTRA are the
// cells of the locals that the loop reads or assigns (with whether it assigns them).
//
// The upvalues that the code assigns are worked on as copies and written back when the run has ended; that is only right if no
// other way into the same cell is used meanwhile, so a cell that is assigned and is reached in more than one place (two upvalues
// of two functions of the unit that are one variable, or a local of the loop's frame that a function of the unit also has as an
// upvalue) is a guard that fails.
// Called as (bind)(...): the parentheses keep argument-dependent lookup from finding std::bind (<functional> is included).
// The natives the unit calls (Native::tier_sig) go into NATS (by their index in the unit): a binding that holds no native with the
// signature the code was made for is a guard that fails.
bool bind(State& S, Closure* root, const UnitMeta& m, std::vector<Closure*>& clos, std::vector<nfcr_W>& fv, Frame* fr,
          const std::vector<std::pair<Cell*, bool>>* extra, std::vector<Native*>* nats) {
  TierState* T = S.tier;
  clos.assign(m.protos.size(), nullptr);
  fv.resize(2 * static_cast<std::size_t>(m.nfv) + static_cast<std::size_t>(m.nsites));
  for (std::size_t j = 2 * static_cast<std::size_t>(m.nfv); j < fv.size(); ++j) fv[j].i = 0;
  if (m.nnat && !nats) return false;
  if (nats) nats->assign(static_cast<std::size_t>(m.nnat), nullptr);
  clos[0] = root;
  if (!root->proto->tier || root->proto->tier->serial != m.protos[0].serial) return false;
  std::vector<std::pair<Cell*, bool>>& cells = T->cellbuf;
  cells.clear();
  if (extra) cells = *extra;
  bool any_written = false;
  for (const std::pair<Cell*, bool>& c : cells) any_written = any_written || c.second;
  for (std::size_t p = 0; p < m.protos.size(); ++p) {
    if (!clos[p]) continue;  // reached only through a call that the code does not make
    Closure* cl = clos[p];
    const MProto& mp = m.protos[p];
    for (const MDep& d : mp.deps) {
      Value v;
      if (!lookup(S, cl, p == 0 ? fr : nullptr, d.kind, d.idx, d.name, d.cell, &v) || !v.is_closure()) return false;
      Closure* c = v.closure();
      const MProto& cp = m.protos[static_cast<std::size_t>(d.callee)];
      if (!c->proto->tier || c->proto->tier->serial != cp.serial) return false;
      Closure*& slot = clos[static_cast<std::size_t>(d.callee)];
      if (slot && slot != c) return false;
      slot = c;
    }
    for (std::size_t j = 0; j < mp.nats.size(); ++j) {
      const NatRef& r = mp.nats[j];
      Value v;
      if (!lookup(S, cl, p == 0 ? fr : nullptr, r.kind, r.idx, r.name, r.cell, &v) || !v.is_native() || !v.native()->tier_sig ||
          r.sig != v.native()->tier_sig)
        return false;
      (*nats)[static_cast<std::size_t>(mp.nbase) + j] = v.native();
    }
    for (const MathRef& r : mp.maths) {
      Value v;
      if (r.kind == 3) {  // `math.floor`: the global holds a table whose field is the function (a field that is there is read raw)
        Value g = S.globals->get_str(S.str(r.name));
        if (g.t != T_TAB) return false;
        v = g.tab()->get_str(S.str(r.field));
      } else if (!lookup(S, cl, p == 0 ? fr : nullptr, r.kind, r.idx, r.name, r.cell, &v)) {
        return false;
      }
      if (native_math_op(v) != r.op) return false;
    }
    for (std::size_t j = 0; j < mp.fvs.size(); ++j) {
      const MFree& f = mp.fvs[j];
      Value v;
      if (!lookup(S, cl, p == 0 ? fr : nullptr, f.kind, f.idx, f.name, false, &v) || ty_of_tag(v.t) != f.ty) return false;
      nfcr_W* w = &fv[2 * (static_cast<std::size_t>(mp.fvbase) + j)];
      if (f.ty == Y_F) w[0].d = v.d;
      else w[0].i = f.ty == Y_B ? (v.t == T_TRUE ? 1 : 0) : v.i;
      w[1].i = (f.sty == Y_N && f.ty == Y_F) ? 1 : 0;
      if (f.kind == 0) {
        cells.push_back(std::make_pair(cl->up[f.idx], f.written));
        any_written = any_written || f.written;
      }
    }
  }
  if (any_written)
    for (std::size_t i = 0; i < cells.size(); ++i)
      if (cells[i].second)
        for (std::size_t j = 0; j < cells.size(); ++j)
          if (j != i && cells[j].first == cells[i].first) return false;
  return true;
}

// What a run counted (tier_counts) goes to its lines: called when it has ended, never for one that was abandoned.
void commit_counts(const UnitMeta& m, const std::vector<nfcr_W>& fv) {
#ifdef NFCAST_COUNT_NODES
  if (!m.nsites) return;
  for (const MProto& mp : m.protos)
    for (std::size_t j = 0; j < mp.counts.size(); ++j) {
      std::uint64_t n = static_cast<std::uint64_t>(fv[static_cast<std::size_t>(2 * m.nfv + mp.sbase) + j].i);
      if (!n) continue;
      const MProto::Count& c = mp.counts[j];
      if (!c.at) c.at = line_count_slot(mp.chunk, mp.fname, c.line);
      if (c.pass) c.at->ci += n;
      else c.at->lb += n * sizeof(Value);  // a global read, as GlobalNode counts it
    }
#else
  (void)m;
  (void)fv;
#endif
}

// The run has ended: the upvalues it assigned get their values, and what it counted is added.
void commit(const UnitMeta& m, const std::vector<Closure*>& clos, const std::vector<nfcr_W>& fv) {
  commit_counts(m, fv);
  for (std::size_t p = 0; p < m.protos.size(); ++p) {
    if (!clos[p]) continue;
    const MProto& mp = m.protos[p];
    for (std::size_t j = 0; j < mp.fvs.size(); ++j) {
      const MFree& f = mp.fvs[j];
      if (!f.written) continue;
      const nfcr_W* w = &fv[2 * (static_cast<std::size_t>(mp.fvbase) + j)];
      Value x;
      switch (f.sty) {
        case Y_I: x = Value::integer(w[0].i); break;
        case Y_F: x = Value::number(w[0].d); break;
        case Y_B: x = Value::boolean(w[0].i != 0); break;
        default: x = w[1].i ? Value::number(w[0].d) : Value::integer(w[0].i); break;
      }
      clos[p]->up[f.idx]->v = x;
    }
  }
}

// ---- calls of natives (Native::tier_sig) ----------------------------------------------------------------------------------------
// A run of a unit that calls natives: the natives it bound, and the calls it made (TierCall). Such a run has its own buffers (a
// native may run script code, and so other compiled code, which would reuse the State's).
struct NativeRun {
  State* S = nullptr;
  std::vector<Native*> nats;
  std::vector<TierCall> log;
  std::vector<Closure*> clos;
  std::vector<nfcr_W> fv;
  const char* fault = nullptr;  // an inconsistency found during the run, raised once it is over
  // A run of a unit that stores into tables (store_call, store_ckpt):
  bool lens = false;                   // the unit takes lengths too
  std::vector<nfcr_W>* fvp = nullptr;  // the free variables' words, which a checkpoint copies
  bool log_full = false;               // the undo log reached TierOptions::store_log
  bool ck = false;                     // a checkpoint was made (the loop's state then is in the TierState)
};

void release(State& S, TierCall& c) {
  if (c.nat_pin >= 0) S.unpin(c.nat_pin);
  for (int p : c.pins) S.unpin(p);
  if (c.thrown_pin >= 0) S.unpin(c.thrown_pin);
  c.nat_pin = c.thrown_pin = -1;
  c.pins.clear();
}

void drop_replay(State& S) {
  for (TierCall& c : S.tier->replay) release(S, c);
  S.tier->replay.clear();
}

// The run has ended: what its natives did stays done. Abandoned: the interpreter redoes the call and meets the same native calls
// first, so they go to the front of the replay queue, in order, ahead of what an enclosing redo has not reached yet.
void end_native_run(State& S, NativeRun& R, bool abandoned) {
  if (R.fault) {
    for (TierCall& c : R.log) release(S, c);
    drop_replay(S);
    S.rt_error(R.fault);
  }
  if (abandoned) {
    S.tier->replay.insert(S.tier->replay.begin(), R.log.begin(), R.log.end());
  } else {
    for (TierCall& c : R.log) release(S, c);
  }
  R.log.clear();
}

// nfcr_Ctx::ncall: compiled code calls native K. The next entry of the replay queue answers it when there is one (this run is part of
// a redo that has not reached the end of what was recorded); otherwise the native runs, as the interpreter would run it, and what it
// gave is recorded. Nonzero (abandon the run) when it raised an error or returned what its signature does not name, so that the
// interpreter, redoing the call, meets the error or the value where it belongs; and before a call that would be too deep.
int native_call(nfcr_Ctx* cx, nfcr_i64 k, const nfcr_W* a, nfcr_W* r) {
  NativeRun& R = *static_cast<NativeRun*>(cx->host);
  State& S = *R.S;
  TierState* T = S.tier;
  Native* nat = R.nats[static_cast<std::size_t>(k)];
  const char* sig = nat->tier_sig;
  std::size_t nargs = std::strlen(sig) - 2;
  TierCall c;
  if (!T->replay.empty()) {
    c = T->replay.front();
    T->replay.pop_front();
    if (c.nat != nat) {
      release(S, c);
      R.fault = "internal: the native calls of a compiled run that was abandoned were not made again in the same order";
      return 1;
    }
    ++S.stats.tier_replays;
  } else {
    if (cx->depth >= cx->maxd) return 1;  // the interpreter reaches the limit at this call and reports it
    Value args[12];
    for (std::size_t i = 0; i < nargs; ++i) {
      const nfcr_W* w = a + 2 * i;
      args[i] = w[1].i == 1 ? Value::number(w[0].d) : w[1].i == 2 ? Value::boolean(w[0].i != 0) : Value::integer(w[0].i);
    }
    Rets out;
    Frame* saved_cur = S.cur;
    int saved_depth = S.depth;
    Value* saved_top = S.top;
    Node* saved_where = S.call_where;
    Native* saved_native = S.cur_native;
    bool saved_nfn = S.nfn;
    S.depth = static_cast<int>(cx->depth);
    c.nat = nat;
    c.nat_pin = S.pin(Value::function(nat));
    try {
      invoke_native(S, nat, args, static_cast<int>(nargs), out, nullptr);
    } catch (Thrown& t) {
      c.thrown_pin = S.pin(t.v);
      c.trace = t.trace;
    } catch (...) {
      c.ex = std::current_exception();
    }
    S.cur = saved_cur;
    S.depth = saved_depth;
    S.top = saved_top;
    S.call_where = saved_where;
    S.cur_native = saved_native;
    S.nfn = saved_nfn;
    for (int i = 0; i < out.n; ++i) c.pins.push_back(S.pin(out.p[i]));
    ++S.stats.tier_native_calls;
  }
  R.log.push_back(c);
  if (c.thrown_pin >= 0 || c.ex) return 1;
  char want = sig[nargs + 1];
  if (want == 'v') {
    r[0].i = r[1].i = 0;
    return c.pins.empty() ? 0 : 1;
  }
  if (c.pins.size() != 1) return 1;
  Value v = S.pinned(c.pins[0]);
  switch (want) {
    case 'i':
      if (v.t != T_INT) return 1;
      r[0].i = v.i;
      r[1].i = 0;
      return 0;
    case 'f':
      if (v.t != T_FLT) return 1;
      r[0].d = v.d;
      r[1].i = 1;
      return 0;
    case 'n':
      if (v.t == T_INT) {
        r[0].i = v.i;
        r[1].i = 0;
        return 0;
      }
      if (v.t != T_FLT) return 1;
      r[0].d = v.d;
      r[1].i = 1;
      return 0;
    default:  // 'b'
      if (v.t != T_TRUE && v.t != T_FALSE) return 1;
      r[0].i = v.t == T_TRUE ? 1 : 0;
      r[1].i = 2;
      return 0;
  }
}

// ---- table stores (docs/notes/ast.md, "Table stores in the C tier") --------------------------------------------------------------
// nfcr_Ctx::tset: a store that compiled code does not make in place. The table has a metatable: the run is abandoned (the
// interpreter looks for __newindex). Else the store is the interpreter's, Table::set_int, after the value the key has now went into
// the undo log; it may grow the array part or the hash part (an allocation, which never collects). Nonzero (abandon the run) also
// when the log is full and may not grow, and when the allocation raised an error: the interpreter raises it again.
int store_call(nfcr_Ctx* cx, nfcr_i64 tw, nfcr_i64 k, nfcr_i64 w, nfcr_i64 tag) {
  NativeRun& R = *static_cast<NativeRun*>(cx->host);
  State& S = *R.S;
  TierState* T = S.tier;
  Table* t = reinterpret_cast<Table*>(tw);
  if (t->meta) return 1;
  if (cx->logn >= cx->logcap) {
    std::size_t cap = static_cast<std::size_t>(cx->logcap), max = T->opt.store_log;
    if (cap >= max) {
      R.log_full = true;
      return 1;
    }
    std::size_t ncap = cap ? cap * 2 : 256;
    if (ncap > max) ncap = max;
    try {
      T->slog.resize(4 * ncap);
    } catch (...) {  // (nothing may be thrown through the compiled code)
      return 1;
    }
    cx->log = T->slog.data();
    cx->logcap = static_cast<nfcr_i64>(ncap);
  }
  Value old = t->get_int(k);
  std::uint32_t size = t->asize;
  const bool append = k == static_cast<nfcr_i64>(size) + 1;
  // An append that takes keys over from the hash part is not undone to the letter (they stay in the array part), which only `#t` of a
  // table with holes shows: the interpreter makes it where a length is taken.
  if (append && R.lens && t->hused && !t->get_int(k + 1).is_nil()) return 1;
  nfcr_W* l = cx->log + 4 * cx->logn;
  l[0].i = tw;
  l[1].i = k;
  std::memcpy(&l[2], &old, sizeof old);
  l[2].i &= 0xff;  // (the bytes after the tag are not part of the value)
  ++cx->logn;
  Value v;
  v.t = static_cast<Tag>(tag);
  v.i = w;
  try {
    t->set_int(S, k, v);
  } catch (...) {
    return 1;
  }
  if (append && t->asize == size + 1) l[2].i = kLogAppend;
  ++S.stats.tier_store_calls;
  return 0;
}

// nfcr_Ctx::ckpt: the loop is at the top of an iteration and has put its live locals and its state into nfcr_Ctx::ck. The stores
// made so far stay, whatever happens: the log is emptied, and the free variables' words are kept as they are now (the upvalues the
// code assigned get these values if the run is abandoned).
void store_ckpt(nfcr_Ctx* cx) {
  NativeRun& R = *static_cast<NativeRun*>(cx->host);
  R.S->tier->ckfv = *R.fvp;
  R.ck = true;
  cx->logn = 0;
}

// The fields of the context for stores, before a run of a unit with the meta data M. OSR: the unit is a loop that was taken over,
// which makes checkpoints.
void store_begin(TierState* T, NativeRun& R, nfcr_Ctx& cx, const UnitMeta& m, std::vector<nfcr_W>& fvb, bool osr) {
  cx.log = nullptr;
  cx.logn = 0;
  cx.logcap = 0;
  cx.logck = NFCR_INT_MAX;
  cx.ck = T->ckw;
  cx.tset = store_call;
  cx.ckpt = store_ckpt;
  if (!m.stores) return;
  std::size_t cap = T->slog.size() / 4;
  if (cap > T->opt.store_log) cap = T->opt.store_log;
  cx.log = T->slog.data();
  cx.logcap = static_cast<nfcr_i64>(cap);
  if (osr) {  // (at most half of the log, so that an iteration has the other half)
    unsigned ck = std::min(T->opt.store_ckpt, T->opt.store_log / 2);
    cx.logck = ck ? ck : 1;
  }
  R.fvp = &fvb;
  R.lens = m.lens;
  T->slog_busy = true;
}

// The run has ended. ABANDONED: the stores in the log are undone, the last first, each by putting back what the key had (a key
// that was not there gets nil, and an append makes the array part shorter again: kLogAppend).
void store_end(State& S, nfcr_Ctx& cx, const UnitMeta& m, bool abandoned) {
  if (!m.stores) return;
  S.tier->slog_busy = false;
  if (!abandoned) return;
  for (nfcr_i64 i = cx.logn; i-- > 0;) {
    const nfcr_W* l = cx.log + 4 * i;
    Table* t = reinterpret_cast<Table*>(l[0].i);
    if (l[2].i == kLogAppend && l[1].i == static_cast<nfcr_i64>(t->asize)) {
      --t->asize;
      continue;
    }
    Value old;
    std::memcpy(&old, &l[2], sizeof old);
    t->set_int(S, l[1].i, old);
  }
  S.stats.tier_store_undone += static_cast<std::uint64_t>(cx.logn);
  cx.logn = 0;
}

// A deeper recursion than the value stack of the interpreter could hold must be left to the interpreter, which reports it.
bool stack_room(State& S, const UnitMeta& m) {
  long avail = static_cast<long>(S.stack_end - S.top);
  long levels = static_cast<long>(S.max_depth) - static_cast<long>(S.depth);
  return levels * (m.max_nslots + 8) + 700 <= avail;
}

// TierOptions::profile: names the sites of V's functions in the profile (MProto::pname), once per version, the first time it runs (its
// shared object, and so the runtime, is loaded by then). Without the runtime's __nfcxx_prof_name the sites keep what dladdr gives.
void name_tier_sites(TierState* T, Version* v) {
  if (!T->opt.profile || v->prof_named) return;
  v->prof_named = true;
  if (!prof_bind(T) || !T->prof_name) return;
  for (const MProto& mp : v->meta.protos)
    if (!mp.pname.empty()) T->prof_name(mp.site, mp.pname.c_str());
}

bool run_version(State& S, Version* v, Closure* cl, const nfcr_W* argv, Rets& out) {
  TierState* T = S.tier;
  if (S.depth >= S.max_depth || !stack_room(S, v->meta) || (v->meta.stores && T->slog_busy)) {
    ++S.stats.tier_bailouts;
    ++S.stats.tier_guard_misses;
    return false;
  }
  NativeRun R;
  R.S = &S;
  bool natives = v->meta.nnat > 0;
  std::vector<Closure*>& clos = natives ? R.clos : T->closbuf;
  std::vector<nfcr_W>& fvb = natives ? R.fv : T->fvbuf;
  if (!(bind)(S, cl, v->meta, clos, fvb, nullptr, nullptr, natives ? &R.nats : nullptr)) {
    ++S.stats.tier_bailouts;
    ++S.stats.tier_guard_misses;
    return false;
  }
  name_tier_sites(T, v);
  nfcr_Ctx cx;
  cx.rtag = 0;
  cx.jb = nullptr;
  cx.depth = S.depth;
  cx.maxd = S.max_depth;
  cx.fv = fvb.data();
  cx.tgt = 0;
  cx.ncall = native_call;
  cx.host = &R;
  store_begin(T, R, cx, v->meta, fvb, false);
  nfcr_W r;
  r.i = 0;
  int rc = v->run(&cx, argv, &r);
  ++v->runs;
  if (natives) end_native_run(S, R, rc != 0);
  store_end(S, cx, v->meta, rc != 0);
  if (rc != 0) {
    ++v->aborts;
    ++S.stats.tier_aborts;
    ++S.stats.tier_bailouts;
    if (v->aborts >= 8 && v->aborts * 4 > v->runs) v->st = Version::Dead;  // it mostly fails: stop trying
    if (R.log_full) {  // a call stores more than the log may hold: the function stays interpreted, and its loops are taken over
      v->st = Version::Dead;
      note(T, "a version is given up: %s", std::string("its stores do not fit the undo log"));
    }
    return false;
  }
  commit(v->meta, clos, fvb);
  ++S.stats.tier_calls;
  switch (v->ret) {
    case Y_I: out.push(Value::integer(r.i)); break;
    case Y_F: out.push(Value::number(r.d)); break;
    case Y_N: out.push(cx.rtag ? Value::number(r.d) : Value::integer(r.i)); break;
    case Y_B: out.push(Value::boolean(r.i != 0)); break;
    default: break;
  }
  return true;
}

// Whether the arguments have the types of version V.
bool fits(const Version* v, const Value* args, int n) {
  if (n < static_cast<int>(v->sig.size())) return false;
  for (std::size_t k = 0; k < v->sig.size(); ++k)
    if (ty_of_tag(args[k].t) != v->sig[k]) return false;
  return true;
}

// Runs a ready version whose argument types match. Sets *MATCHED when there was one (even if it fell back). *GIVEN_UP is set when a
// version for these argument types was given up: nothing is asked for them again (find_version would find it).
bool try_versions(State& S, TierProto* tp, Closure* cl, Value* args, int n, Rets& out, bool* any_ready, bool* matched, bool* given_up) {
  for (std::size_t i = 0; i < tp->vers.size(); ++i) {
    Version* v = tp->vers[i].get();
    if (v->st != Version::Ready) {
      if (v->st == Version::Dead && fits(v, args, n)) *given_up = true;
      continue;
    }
    *any_ready = true;
    if (n < static_cast<int>(v->sig.size())) continue;
    nfcr_W argv[kMaxParams];
    bool ok = true;
    for (std::size_t k = 0; k < v->sig.size(); ++k) {
      Ty t = ty_of_tag(args[k].t);
      if (t != v->sig[k]) {
        ok = false;
        break;
      }
      if (t == Y_F) argv[k].d = args[k].d;
      else argv[k].i = t == Y_B ? (args[k].t == T_TRUE ? 1 : 0) : args[k].i;
    }
    if (!ok) continue;
    *matched = true;
    return run_version(S, v, cl, argv, out);
  }
  return false;
}

// ================================================================================================================================
// on-stack replacement
// ================================================================================================================================
// The types of the live locals of a loop, as the frame holds them now; false when one is not a number or a boolean.
const Value& osr_local(Frame& f, int slot, bool cell) {
  const Value& x = f.base[slot];
  return cell ? static_cast<Cell*>(x.o)->v : x;
}

bool osr_signature(Frame& f, const std::vector<int>& slots, const std::vector<char>& cells, std::vector<Ty>& sig) {
  sig.clear();
  for (std::size_t k = 0; k < slots.size(); ++k) {
    Ty t = ty_of_tag(osr_local(f, slots[k], cells[k]).t);
    if (t == Y_UNK) return false;
    sig.push_back(t);
  }
  return true;
}

Version* find_osr_version(TierLoop* tl, const std::vector<Ty>& sig, int style) {
  for (std::unique_ptr<Version>& v : tl->vers)
    if (v->style == style && v->sig == sig) return v.get();
  return nullptr;
}

// The loop has been hot, or has not been looked at yet: lower it with the locals it has live, and build it. TL->in_slots is set when
// the loop could be lowered; a loop that cannot be is looked at again later, up to kMaxRejects times.
void osr_reject(State& S, TierLoop* tl, const std::string& why) {
  TierState* T = S.tier;
  tl->reason = why;
  if (!tl->counted) {
    tl->counted = true;
    ++S.stats.tier_osr_ineligible;
  }
  ++tl->rejects;
  tl->edges = 0;
  if (tl->rejects >= kMaxRejects) tl->dead = true;
  else tl->next_try = T->opt.loop_threshold * (1u << (2 * tl->rejects));
  note(T, "loop not taken over: %s", why);
}

void osr_request(State& S, TierProto* tp, TierLoop* tl, Frame& f, Node* loop, int style) {
  TierState* T = S.tier;
  resolve(T);
  Unit U;
  Fail fl;
  U.osr_frame = &f;
  if (!build_unit(S, U, f.cl, fl, loop, style)) return osr_reject(S, tl, fl.why);
  tl->in_slots = U.protos[0]->in_slots;
  tl->in_cell = U.protos[0]->in_cell;
  tl->in_written = U.protos[0]->in_written;
  tl->in_known = true;
  std::vector<Ty> sig;
  if (!osr_signature(f, tl->in_slots, tl->in_cell, sig)) return osr_reject(S, tl, "a local used in the loop is not a number or a boolean");
  tl->rejects = 0;
  tl->reason.clear();
  tl->edges = 0;  // another version (other types of the locals) has to earn its compile by its own iterations
  tl->next_try = T->opt.loop_threshold;
  if (find_osr_version(tl, sig, style)) return;
  std::unique_ptr<Version> v(new Version());
  v->sig = sig;
  v->style = style;
  v->T = nullptr;
  Infer in(U);
  if (!in.run(sig)) {
    v->st = Version::Rejected;
    v->why = in.error;
    if (!tl->counted) {
      tl->counted = true;
      ++S.stats.tier_osr_ineligible;
    }
    note(T, "loop not compiled with these types: %s", in.error);
    tl->vers.push_back(std::move(v));
    return;
  }
  v->ret = in.insts[0].ret;
  v->meta = make_meta(U);
  set_storage_types(v->meta, U, in);
  v->meta.protos[0].serial = tp->serial;  // the guard checks that the closure that runs the loop is of the function the loop is in
  v->in_slots = tl->in_slots;
  v->in_cell = tl->in_cell;
  v->in_written = tl->in_written;
  const ProtoIR& P = *U.protos[0];
  for (int var : P.pvars) v->out_ty.push_back(in.insts[0].vty[static_cast<std::size_t>(var)]);
  Version* raw = v.get();
  tl->vers.push_back(std::move(v));
  if (start_il_direct(S, raw, U, in)) return;
  Gen g(U, in, T->opt.profile);
  start_build(S, raw, g.source(T->rt_text));
}

// Runs the compiled loop V from the state ST: 1 when it ran to the end and the live locals are written back, 2 when it ran into a
// `return` (the value is pushed on the frame's results), 0 when it did not run. Nothing is touched then: the compiled loop works on
// copies and its stores into tables are undone, and the interpreter goes on from where it was. 3: the run was abandoned after a
// checkpoint (a loop that stores into tables), and the interpreter goes on from there: the locals and the upvalues have the values
// they had at the checkpoint, the stores made since are undone, and ST is the state of the loop then.
int osr_run(State& S, Frame& f, Version* v, TierLoopState& st) {
  TierState* T = S.tier;
  std::size_t n = v->sig.size();
  std::vector<std::pair<Cell*, bool>>& extra = T->extrabuf;
  extra.clear();
  for (std::size_t k = 0; k < n; ++k)
    if (v->in_cell[k]) extra.push_back(std::make_pair(static_cast<Cell*>(f.base[v->in_slots[k]].o), static_cast<bool>(v->in_written[k])));
  NativeRun R;
  R.S = &S;
  bool natives = v->meta.nnat > 0;
  std::vector<Closure*>& clos = natives ? R.clos : T->closbuf;
  std::vector<nfcr_W>& fvb = natives ? R.fv : T->fvbuf;
  const char* why = S.depth >= S.max_depth ? "the depth" : !stack_room(S, v->meta) ? "the stack" : !(bind)(S, f.cl, v->meta, clos, fvb, &f, &extra, natives ? &R.nats : nullptr) ? "a binding" : nullptr;
  if (!why && v->meta.stores && T->slog_busy) why = "the undo log";
  if (why) {
    ++S.stats.tier_osr_bailouts;
    ++v->runs;  // a guard that keeps failing (a cell reached in two ways, say) is given up like a run that keeps being abandoned
    ++v->aborts;
    if (v->aborts >= 8 && v->aborts * 4 > v->runs) v->st = Version::Dead;
    note(T, "loop: a guard failed: %s", std::string(why));
    return 0;
  }
  name_tier_sites(T, v);
  nfcr_W argv[kMaxLive + 3];
  nfcr_W out[2 * kMaxLive + 2];
  for (std::size_t k = 0; k < n; ++k) {
    const Value& x = osr_local(f, v->in_slots[k], v->in_cell[k]);
    if (v->sig[k] == Y_F) argv[k].d = x.d;
    else argv[k].i = v->sig[k] == Y_B ? (x.t == T_TRUE ? 1 : 0) : x.i;
  }
  if (st.kind == TierLoopState::FOR_INT) {
    argv[n].i = st.i;
    argv[n + 1].i = static_cast<nfcr_i64>(st.count);
    argv[n + 2].i = st.step;
  } else if (st.kind == TierLoopState::FOR_FLT) {
    argv[n].d = st.d;
    argv[n + 1].d = st.limit;
    argv[n + 2].d = st.dstep;
  }
  nfcr_Ctx cx;
  cx.rtag = 0;
  cx.jb = nullptr;
  cx.depth = S.depth;
  cx.maxd = S.max_depth;
  cx.fv = fvb.data();
  cx.tgt = 0;
  cx.ncall = native_call;
  cx.host = &R;
  store_begin(T, R, cx, v->meta, fvb, true);
  int rc = v->run(&cx, argv, out);  // 0: the loop ended, 1: the run was abandoned, 2: the function returned
  ++v->runs;
  if (natives) end_native_run(S, R, rc == 1);
  store_end(S, cx, v->meta, rc == 1);
  // The live locals get the values in W (also when the function returns: a closure may hold the cell of a local).
  auto locals_back = [&](const nfcr_W* w) {
    for (std::size_t k = 0; k < n; ++k) {
      Value& x = v->in_cell[k] ? static_cast<Cell*>(f.base[v->in_slots[k]].o)->v : f.base[v->in_slots[k]];
      switch (v->out_ty[k]) {
        case Y_I: x = Value::integer(w[2 * k].i); break;
        case Y_F: x = Value::number(w[2 * k].d); break;
        case Y_B: x = Value::boolean(w[2 * k].i != 0); break;
        case Y_T: break;  // a table: the loop cannot assign the local, and the frame holds it
        default: x = w[2 * k + 1].i ? Value::number(w[2 * k].d) : Value::integer(w[2 * k].i); break;
      }
    }
  };
  if (rc == 1) {
    ++v->aborts;
    ++S.stats.tier_osr_bailouts;
    note(T, "loop: a run was abandoned%s", std::string(R.ck ? " after a checkpoint" : ""));
    if (v->aborts >= 8 && v->aborts * 4 > v->runs) v->st = Version::Dead;
    if (R.log_full) {  // one iteration stores more than the log may hold: the loops inside it are taken over instead
      v->st = Version::Dead;
      note(T, "a loop's version is given up: %s", std::string("the stores of an iteration do not fit the undo log"));
    }
    if (!R.ck) return 0;
    ++S.stats.tier_osr_resumes;
    commit(v->meta, clos, T->ckfv);
    locals_back(T->ckw);
    if (st.kind == TierLoopState::FOR_INT) {
      st.i = T->ckw[2 * n].i;
      st.count = static_cast<std::uint64_t>(T->ckw[2 * n + 1].i);
    } else if (st.kind == TierLoopState::FOR_FLT) {
      st.d = T->ckw[2 * n].d;
    }
    return 3;
  }
  ++S.stats.tier_osr_runs;
  commit(v->meta, clos, fvb);
  locals_back(out);
  if (rc != 2) return 1;
  switch (v->ret) {  // the function returns
    case Y_I: f.rets->push(Value::integer(out[2 * n].i)); break;
    case Y_F: f.rets->push(Value::number(out[2 * n].d)); break;
    case Y_B: f.rets->push(Value::boolean(out[2 * n].i != 0)); break;
    case Y_N: f.rets->push(out[2 * n + 1].i ? Value::number(out[2 * n].d) : Value::integer(out[2 * n].i)); break;
    default: break;
  }
  return 2;
}

// A count run keeps the C tier out unless it was asked to take part (tier_counts): what it took over would be missing from the counts
// of the lines, or of the JIT's loops (NFCAST_JIT_COUNT, NFCXX_PROFILE_IR).
bool counting(const TierState* T) { return !tier_counts() && (counting_lines() || (T->opt.jit && jit::count::enabled())); }

bool want_compile(TierState* T, TierProto* tp, std::uint32_t count, std::uint32_t threshold) {
  if (T->opt.mode == TierOptions::Off) return false;
  if (count < threshold) return false;
  if (tp->retry_at && tp->calls < tp->retry_at) return false;
  return tp->vers.size() < kMaxVersions;
}

}  // namespace

#ifdef NFCAST_COUNT_NODES
bool line_counts_tier() { return tier_counts(); }
#endif

// ---- the hooks ------------------------------------------------------------------------------------------------------------------
bool tier_replay(State& S, Native* nat, Rets& out) {
  TierState* T = S.tier;
  if (T->replay.empty()) return false;
  TierCall c = T->replay.front();
  T->replay.pop_front();
  if (c.nat != nat) {
    release(S, c);
    drop_replay(S);
    S.rt_error("internal: the native calls of a compiled run that was abandoned were not made again in the same order");
  }
  ++S.stats.tier_replays;
  if (c.thrown_pin >= 0) {
    Thrown t;
    t.v = S.pinned(c.thrown_pin);
    t.trace = c.trace;
    release(S, c);
    S.pending = t.v;
    throw t;
  }
  if (c.ex) {
    std::exception_ptr e = c.ex;
    release(S, c);
    std::rethrow_exception(e);
  }
  for (int p : c.pins) out.push(S.pinned(p));
  release(S, c);
  return true;
}

bool tier_dispatch(State& S, Closure* cl, Value* args, int n, Rets& out) {
  TierState* T = S.tier;
  Proto* p = cl->proto;
  if (p->vararg || p->bc) return false;  // a function from a binary chunk is not lowered (nfcast_bytecode.cpp)
  if (!T->pending.empty() && (++T->tick & 15) == 0) poll_pending(S);
  TierProto* tp = p->tier ? p->tier : new_tier_proto(S, p);
  if (tp->dead) return false;
  bool any_ready = false, matched = false, given_up = false;
  if (try_versions(S, tp, cl, args, n, out, &any_ready, &matched, &given_up)) return true;
  if (matched) return false;  // it ran and fell back (already counted)
  ++tp->calls;
  std::vector<Ty> sig;
  if (!given_up && want_compile(T, tp, tp->calls, T->opt.threshold) && signature(args, n, p->nparams, sig) && !find_version(tp, sig) &&
      !counting(T)) {
    request(S, tp, cl, sig);
    bool ready2 = false, given2 = false;
    if (try_versions(S, tp, cl, args, n, out, &ready2, &matched, &given2)) return true;  // a synchronous compile is ready now
    if (matched) return false;
    any_ready = any_ready || ready2;
  }
  if (any_ready) {  // a compiled version exists, for other argument types, and nothing made one for these in time
    ++S.stats.tier_bailouts;
    ++S.stats.tier_guard_misses;
  }
  return false;
}

void tier_backedge(Frame& f) {
  State& S = *f.S;
  TierState* T = S.tier;
  Proto* p = f.cl->proto;
  if (p->vararg) return;
  TierProto* tp = p->tier ? p->tier : new_tier_proto(S, p);
  if (tp->dead) return;
  if (++tp->edges != T->opt.loop_threshold) return;
  if (T->opt.mode == TierOptions::Off || tp->vers.size() >= kMaxVersions) return;
  // The arguments the activation started with are not known any more; the parameters as they are now give the signature (a
  // version for a signature that never comes is merely never used).
  std::vector<Ty> sig;
  for (int k = 0; k < p->nparams; ++k) {
    Ty t = ty_of_tag(f.base[k].t);
    if (t == Y_UNK) return;
    sig.push_back(t);
  }
  if (find_version(tp, sig) || counting(T)) return;
  request(S, tp, f.cl, sig);
}

// The machine-code tier, at the same takeover point as the C tier: 1 when the compiled loop ran to its end, 0 when the loop is not
// taken over (the interpreter goes on, and the C tier may still take the loop over). Its guard, like the C tier's, is checked at every
// takeover, and a loop whose guard failed is left to the interpreter until it is entered anew.
int jit_enter(State& S, Frame& f, TierLoop* tl, TierLoopState& st) {
  if (!jit::entry_ok(f, *tl->jit)) {
    ++S.stats.jit_guard_misses;
    ++S.stats.jit_bailouts;
    tl->jit_blocked = true;
    return 0;
  }
  // The code runs the loop to its end; each deopt (a zero divisor, a table element outside the array part, ...) runs the unit it stopped in
  // in the interpreter and goes on in the code (jit::run). A zero divisor raises the error from there. A call whose result was not the
  // kind the code expected, or whose callee raised an error, leaves the code: the interpreter finishes that iteration (kRunGo: the loop
  // goes on in the interpreter from ST, which run() sets; kRunStop: it ended there), and the callee's error is raised by run().
  // TierOptions::profile: the run of the code is one call of the loop's site; the exit is recorded when run() leaves by an error too.
  struct ProfCall {
    void (*exit)(std::uint32_t) = nullptr;
    std::uint32_t site = 0;
    ~ProfCall() {
      if (exit) exit(site);
    }
  } pc;
  TierState* T = S.tier;
  if (T->opt.profile && prof_bind(T)) {
    pc.site = jit_site(tl->jit->symbol);
    if (!tl->jit_prof_named && T->prof_name) T->prof_name(pc.site, tl->jit->symbol.c_str());
    tl->jit_prof_named = true;
    pc.exit = T->prof_exit;
    T->prof_enter(pc.site);
  }
  std::uint64_t bails = S.stats.jit_bailouts;
  int r = jit::run(f, *tl->jit, st, S.stats.jit_bailouts);
  ++tl->jit_runs;
  if ((r == jit::kRunGo || r == jit::kRunStop) && S.stats.jit_bailouts != bails) {  // (a call's mismatch is not a bailout)
    if (++tl->jit_entry_finishes >= 4) {
      tl->jit_blocked = true;  // this entry of the loop meets values the code was not made for: the interpreter has the rest of it
      if (++tl->jit_finishes >= 8 && tl->jit_finishes * 4 > tl->jit_runs) {
        tl->jit_refused = true;  // jit_take_over leaves the loop alone from now on; the code stays until the function goes
        note(S.tier, "loop: the machine code is given up: %s", std::string("it was left at an operation in more than a quarter of its runs"));
      }
    }
  }
  if (r == jit::kRunTierUp) {
    // The counter reached the threshold: the C tier is asked for the loop at this edge (tier_loop's OSR path, which counts edges
    // against next_try), and the interpreter runs the iteration ST names. Until a version is ready the machine code runs the loop, and
    // leaves again after another threshold to look (an asynchronous compile is polled at the edges); a loop the C tier cannot
    // compile is left to the machine code for good.
    ++S.stats.jit_tierups;
    // The first time only: the request is made once (a later exit finds it compiling, and only polls it; the OSR path counts the edges
    // of a request the C tier turned down towards its next try, as it does for any loop).
    if (!tl->jit_tierup && tl->edges < tl->next_try) tl->edges = tl->next_try - 1;  // the OSR path adds this edge
    tl->jit_tierup = true;
    tl->jit->tierup_count = 0;
    return 3;
  }
  if (r == jit::kRunGo || r == jit::kRunStop) return r == jit::kRunGo ? 3 : 1;
  ++S.stats.jit_entries;
  return 1;
}

int jit_take_over(State& S, Frame& f, Node* loop, TierLoop* tl, TierLoopState& st, bool edge) {
  TierState* T = S.tier;
  if (!edge) {  // a loop that is entered anew is tried again
    tl->jit_blocked = false;
    tl->jit_entry_finishes = 0;
  }
  if (tl->jit_blocked) return 0;
  // A loop node is an integer loop or a float loop, by the values its start and step have (NumForNode): code compiled for the other
  // kind does not run this entry, which the interpreter goes on with.
  if (tl->jit_refused) return 0;
  if (tl->jit) return tl->jit->kind == st.kind ? jit_enter(S, f, tl, st) : 0;
  if (!edge) return 0;
  if (++tl->jit_edges < T->opt.loop_threshold) return 0;
  std::string why;
  std::unique_ptr<jit::Code> c = jit::compile(loop, st.kind, f, why, T->opt.osr && !jit::count::enabled() ? T->opt.jit_tierup : 0);
  if (!c) {
    tl->jit_refused = true;
    ++S.stats.jit_refused;
    note(T, "loop not compiled to machine code: %s", why);
    return 0;
  }
  ++S.stats.jit_compiled;
  tl->jit = std::move(c);
  return jit_enter(S, f, tl, st);
}

int tier_osr(State& S, Frame& f, Node* loop, TierLoop* tl, TierLoopState& st, bool edge);

int tier_loop(Frame& f, Node* loop, TierLoop*& hook, TierLoopState& st, bool edge) {
  State& S = *f.S;
  TierState* T = S.tier;
  if (T->opt.mode == TierOptions::Off || (!T->opt.osr && !T->opt.jit) || f.inlined) return 0;
  // With line counts a tier takes work over only when its figures join them: the JIT in a merged run (jit::count::merged), the C tier
  // when it counts (tier_counts).
  const bool use_jit = T->opt.jit && (!counting_lines() || jit::count::merged());
  if (counting_lines() && !use_jit && !tier_counts()) return 0;
  TierLoop* tl = hook;
  if (!tl) {
    Proto* p = f.cl->proto;
    TierProto* tp = p->tier ? p->tier : new_tier_proto(S, p);
    tp->loops.emplace_back(new TierLoop());
    tl = hook = tp->loops.back().get();
    tl->next_try = T->opt.loop_threshold;
    tl->line = loop->line;
  }
  // The machine code first; after its tier-up (tl->jit_tierup), the C tier first, and the machine code while the C tier has nothing
  // ready for this entry (still compiling, the guard of its versions failed, or the loop is not one it compiles).
  if (use_jit && !tl->jit_tierup)
    if (int r = jit_take_over(S, f, loop, tl, st, edge)) return r;
  // After a tier-up the interpreter sees one edge per threshold of iterations, not every 16th: an asynchronous compile is polled at each.
  if (tl->jit_tierup && edge && !T->pending.empty()) poll_pending(S);
  if (int r = tier_osr(S, f, loop, tl, st, edge)) return r;
  if (use_jit && tl->jit_tierup) {
    // The C tier will not have it (the loop cannot be lowered, or every version it built failed or was turned down, and a version is
    // not built again for the same types): the machine code keeps the loop and stops counting.
    bool gave_up = tl->dead;
    if (!gave_up && !tl->vers.empty()) {
      gave_up = true;
      for (std::unique_ptr<Version>& v : tl->vers)
        if (v->st == Version::Building || v->st == Version::Ready) gave_up = false;
    }
    if (gave_up && tl->jit) tl->jit->tierup_count = jit::kTierUpNever;
    return jit_take_over(S, f, loop, tl, st, edge);
  }
  return 0;
}

// The C tier's on-stack replacement of LOOP (TierOptions::osr): counts the edge, asks for a compile when there are enough, and runs a
// version that is ready for the frame's types. 0 when the interpreter goes on.
int tier_osr(State& S, Frame& f, Node* loop, TierLoop* tl, TierLoopState& st, bool edge) {
  TierState* T = S.tier;
  if (!T->opt.osr || tl->dead) return 0;
  if (edge) {
    if (!T->pending.empty() && (++T->tick & 15) == 0) poll_pending(S);
    ++tl->edges;
  } else {
    tl->blocked = false;  // a loop that is entered anew is tried again
  }
  if (tl->blocked) return 0;
  bool ready = false;
  for (std::unique_ptr<Version>& v : tl->vers)
    if (v->st == Version::Ready) ready = true;
  std::vector<Ty> sig;
  bool have_sig = false;
  if (ready && tl->in_known) {
    have_sig = osr_signature(f, tl->in_slots, tl->in_cell, sig);
    if (have_sig) {
      Version* v = find_osr_version(tl, sig, st.kind);
      if (v && v->st == Version::Ready) {
        int r = osr_run(S, f, v, st);
        if (r == 1 || r == 2) return r;
        tl->blocked = true;  // abandoned, or a guard failed: the interpreter goes on, and does not try again at every edge
        return r;            // (3: from the checkpoint the run made, which is in ST)
      }
    }
  }
  if (edge && tl->edges >= tl->next_try && tl->vers.size() < kMaxVersions && !counting(T)) {
    // A version for these types is there already (it is being built, was refused, failed or was given up, or its run has just been
    // abandoned): the request would lower the loop only to find it.
    if (tl->in_known && (have_sig || osr_signature(f, tl->in_slots, tl->in_cell, sig)) && find_osr_version(tl, sig, st.kind)) {
      tl->edges = 0;
      return 0;
    }
    Proto* p = f.cl->proto;
    TierProto* tp = p->tier ? p->tier : new_tier_proto(S, p);
    osr_request(S, tp, tl, f, loop, st.kind);
    if (tl->dead) return 0;
    // A synchronous compile is ready now.
    if (tl->in_known && osr_signature(f, tl->in_slots, tl->in_cell, sig)) {
      Version* v = find_osr_version(tl, sig, st.kind);
      if (v && v->st == Version::Ready) {
        int r = osr_run(S, f, v, st);
        if (r == 1 || r == 2) return r;
        tl->blocked = true;
        return r;
      }
    }
  }
  return 0;
}

void tier_init_from_env(State& S) {
  const char* e = std::getenv("NFCAST_TIER");
  if (!e || !*e) return;
  std::string m = e;
  if (m == "0" || m == "off" || m == "no") return;
  TierOptions o;
  o.mode = m == "async" ? TierOptions::Async : TierOptions::Sync;
  if (const char* t = std::getenv("NFCAST_TIER_THRESHOLD")) {
    long v = std::atol(t);
    if (v > 0) o.threshold = o.loop_threshold = static_cast<unsigned>(v);
  }
  if (const char* r = std::getenv("NFCAST_TIER_OSR")) o.osr = !(r[0] == '0' && !r[1]);
  if (const char* sh = std::getenv("NFCAST_TIER_SHARE")) o.share = static_cast<unsigned>(std::atoi(sh));
  if (const char* p = std::getenv("NFCAST_TIER_PROFILE")) o.profile = !(p[0] == '0' && !p[1]);
  if (const char* u = std::getenv("NFCAST_JIT_TIERUP")) o.jit_tierup = static_cast<unsigned>(std::atol(u));
  if (const char* d = std::getenv("NFCAST_TIER_DIRECT")) o.direct = !(d[0] == '0' && !d[1]);
  if (const char* g = std::getenv("NFCAST_TIER_UPGRADE")) o.upgrade = !(g[0] == '0' && !g[1]);
  if (const char* x = std::getenv("NFCAST_TIER_IL_MAX")) o.il_max = static_cast<unsigned>(std::atol(x));
  if (const char* x = std::getenv("NFCAST_TIER_STORE_LOG")) o.store_log = static_cast<unsigned>(std::atol(x));
  if (const char* x = std::getenv("NFCAST_TIER_STORE_CKPT")) o.store_ckpt = static_cast<unsigned>(std::atol(x));
  S.enable_tier(o);
}

void tier_shutdown(State& S) {
  if (!S.tier) return;
  TierState* T = S.tier;
  for (Version* v : T->pending) v->T = nullptr;  // the versions are freed with their functions; the objects are gone already
  for (Version* v : T->queued) v->T = nullptr;
  T->pending.clear();
  T->queued.clear();
  delete T;
  S.tier = nullptr;
}

TierOptions::Route TierOptions::default_route() {
  const char* e = std::getenv("NFCAST_TIER_JIT");
  if (e && std::strcmp(e, "il") == 0) return Il;
  return e && (std::strcmp(e, "pathb") == 0 || std::strcmp(e, "pathb-jit") == 0) ? Jit : SharedObject;  // ("pathb-jit": the name from before pathb-jit)
}

TierOptions State::tier_options() const {
  if (tier) return tier->opt;
  TierOptions off;
  off.mode = TierOptions::Off;
  return off;
}

void State::enable_tier(const TierOptions& opt) {
  if (opt.mode == TierOptions::Off) {
    if (tier) tier->opt.mode = TierOptions::Off;
    return;
  }
  if (!tier) {
    tier = new TierState();
    const char* d = std::getenv("NFCAST_TIER_DEBUG");
    tier->debug = d && d[0] == '1';
  }
  bool was_resolved = tier->resolved;
  tier->opt = opt;
  if (was_resolved) tier->resolved = false;  // the driver or the directories may have changed
  tier->qapi_tried = false;                  // or the library
}

void State::tier_wait() {
  if (!tier) return;
  while (!tier->pending.empty() || !tier->queued.empty()) {
    for (std::size_t i = 0; i < tier->pending.size(); ++i) bld::wait(tier->pending[i]->child, true, tier->opt.timeout);
    poll_pending(*this);
  }
}

std::vector<std::uint64_t> State::tier_merkle(const Value& fn, const Value* args, int n) {
  std::vector<std::uint64_t> all;
  if (!tier || !fn.is_closure()) return all;
  std::vector<Ty> sig;
  Closure* cl = fn.closure();
  if (!signature(args, n, cl->proto->nparams, sig)) return all;
  Unit U;
  Fail f;
  if (!build_unit(*this, U, cl, f)) return all;
  Infer in(U);
  if (!in.run(sig)) return all;
  UnitMeta m = make_meta(U);
  set_storage_types(m, U, in);
  merkle_unit(U, sig, m, in.insts[0].ret, &all, tier->opt.profile);
  return all;
}

std::string State::tier_loops(const Value& fn) {
  if (!tier) return "off";
  if (!fn.is_closure()) return "not a script function";
  TierProto* tp = fn.closure()->proto->tier;
  std::string s;
  if (tp)
    for (std::unique_ptr<TierLoop>& tl : tp->loops) {
      std::string one = "line " + std::to_string(tl->line) + ":";
      bool any = false;
      for (std::unique_ptr<Version>& v : tl->vers) {
        std::string sg;
        for (Ty t : v->sig) sg += ty_ch(t);
        any = true;
        switch (v->st) {
          case Version::Ready: one += " compiled " + sg + ";"; break;
          case Version::Building: one += " compiling " + sg + ";"; break;
          case Version::Rejected: one += " ineligible for " + sg + ": " + v->why + ";"; break;
          case Version::Failed: one += " failed for " + sg + ": " + v->why + ";"; break;
          case Version::Dead: one += " abandoned " + sg + ";"; break;
        }
      }
      if (!tl->reason.empty()) {
        one += " ineligible: " + tl->reason + ";";
        any = true;
      }
      if (!any) one += " cold;";
      one.erase(one.size() - 1);
      if (!s.empty()) s += "; ";
      s += one;
    }
  return s.empty() ? "cold" : s;
}

std::string State::tier_state(const Value& fn) {
  if (!tier) return "off";
  if (!fn.is_closure()) return "not a script function";
  Proto* p = fn.closure()->proto;
  TierProto* tp = p->tier;
  if (!tp) return "cold";
  std::string s;
  for (std::unique_ptr<Version>& v : tp->vers) {
    if (!s.empty()) s += "; ";
    switch (v->st) {
      case Version::Ready: s += "compiled " + sig_str(v->sig, v->ret); break;
      case Version::Building: s += "compiling " + sig_str(v->sig, v->ret); break;
      case Version::Rejected: s += "ineligible for " + sig_str(v->sig, Y_V) + ": " + v->why; break;
      case Version::Failed: s += "failed for " + sig_str(v->sig, Y_V) + ": " + v->why; break;
      case Version::Dead: s += "abandoned " + sig_str(v->sig, v->ret) + " (it keeps bailing out)"; break;
    }
  }
  if (!tp->reason.empty()) {
    if (!s.empty()) s += "; ";
    s += "ineligible: " + tp->reason;
  }
  return s.empty() ? "cold" : s;
}

}  // namespace nfcast
