// nfcast JIT: x86-64 machine code for the loops of the AST interpreter (docs/notes/ast.md, "JIT"). The loop is read through the
// tier's view of its nodes (tier_view), the same one the C tier lowers from, and only the subset listed in the notes is encoded:
// integers and floats (the float operators + - * / // % ^ and unary minus, the comparisons of two floats and of an integer with a float
// as the interpreter does them, and the mixed arithmetic of an integer and a float), integer `//` and `%` (floor division and modulo,
// as the interpreter's), the bitwise operators & | ~ (binary xor), << and >> and unary ~ on integers, comparisons of two integers,
// and/or/not in conditions, if, while, repeat, numeric for loops with a constant step (integer or float, not zero; an integer loop
// takes a float limit as the interpreter clips it, and a loop with a float start or step is a float loop), break, and locals. Integer arithmetic wraps as the interpreter's does, and the bitwise operators never fail. The one
// operation that can fail is integer `//` or `%` by zero, and the table operations of the array part (table elements, see "Table
// elements" in the notes): the code then stops, writes its locals back, and the interpreter runs the unit the operation is in (the
// deopt, see run()); a zero divisor raises its error there, a table operation goes on. Table constructors, table locals and fields
// with constant names are compiled too ("Tables made in the loop", "Fields"). A call of a Lua function ("The calls" in the
// notes) is made by the interpreter's own call path through a helper, once: a result of another kind, or the callee's error, leaves the
// code, and the interpreter finishes the iteration (see Code::Site, CALL). Everything else outside the subset makes compile() refuse the loop.
//
// Types. Every local (and every hidden variable of a for loop) has one static type for the whole loop: an integer or a float. The
// type of a live-in is the type of its value when the loop is compiled (compile() reads the frame), and the entry guard checks it at
// every takeover; a local the loop declares takes the type of its first value, and an assignment of the other type is refused.
// The word of a float is its IEEE double bit pattern; every operation of a float is SSE2 on it.
//
// Registers. The machine code has one 64-bit word per local (and per hidden variable of a for loop) in an array REGS, whose address
// is in RBX (callee-saved, pushed at the entry). RAX, RCX and RDX are scratch; a binary operation of two compound operands evaluates
// its left operand, pushes it, evaluates the right one, and pops the left one into RAX (a constant or a local operand is read directly,
// with no push). There is no memory but REGS, the tables, and the frame slots of the table locals. The calls are to the interpreter's own functions, through the
// addresses of the wrappers below (jit_pow, jit_fmod, jit_fidiv, the comparisons of an integer with a float, jit_eq, jit_forlimit,
// and the helpers that allocate: jit_store_helper, jit_setfield_helper, jit_table_helper): the code keeps no value in a caller-saved register across them, and the stack is aligned for each. Otherwise the code has no side
// effects: whatever the entry guard does not cover cannot be observed before the loop ends.
//
// Register allocation. The four most referenced words (weighted by loop depth) live in R12-R15 for the whole loop instead of in
// REGS. They are loaded from REGS at the entry (after the guard, which reads only the frame) and every exit of the loop goes through
// the epilogue, which stores back the live-ins the loop assigns before the callee-saved registers are restored. The loop has no
// other exit: no operation can fail except the zero divisor, which deopts. So the frame sees the words only at entry and at that write-back.
// The code is generated twice: once with every word in memory to count the references, then with the allocation.
//
// Tables. A table local (a live-in, or one the loop declares) is a register with its Table* word, and its frame slot holds the table
// at all times: the collector reads the frame, never the registers. A table element is read or written in the array
// part, at offsets of the Table and its Values taken from the interpreter's own layout (table_offsets, value_layout_ok); every other
// access is a deopt, and the interpreter goes on with the unit it is in (see run()). The code keeps no table field in a register: it reads
// arr and asize at each access.
#include "nfcast_jit.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <initializer_list>
#include <map>
#include <set>

#include "nfcast_impl.hpp"
#include "nfcast_jitprof.hpp"

#if defined(__x86_64__) && defined(__linux__)
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <mutex>

#include "../../tools/qbe-as/x86-encode.h"
#define NFCAST_JIT_X64 1
#else
#define NFCAST_JIT_X64 0
#endif

namespace nfcast {
namespace jit {

bool available() { return NFCAST_JIT_X64 != 0; }

Code::~Code() {
#if NFCAST_JIT_X64
  prof_unregister(*this);  // the profiler keeps its samples of the code (and a copy of its bytes) for the report
  count_unregister(*this);  // the counting runtime keeps the counts (they are in the mapping)
  if (mem) munmap(mem, size);
#endif
}

// A word of REGS as the frame's value: an integer, or a float from its bits.
static Value word_value(bool flt, std::int64_t w) {
  if (!flt) return Value::integer(w);
  double d;
  std::memcpy(&d, &w, sizeof d);
  return Value::number(d);
}

// The word of a live-in: its integer, or the bits of its float (the guard has checked the type).
static std::int64_t value_word(const Value& v) {
  if (v.t != T_FLT) return v.i;
  std::int64_t w;
  std::memcpy(&w, &v.d, sizeof w);
  return w;
}

// The entry guard of one version of a loop's code, in two parts: the kinds of the live-ins, and the rest (the depth, the bindings of
// the math functions).
static bool kinds_ok(const Frame& f, const Code& c) {
  for (std::size_t k = 0; k < c.in_slots.size(); ++k) {
    std::size_t r = static_cast<std::size_t>(c.in_regs[k]);
    auto want = c.reg_tab[r] ? T_TAB : c.reg_float[r] ? T_FLT : T_INT;
    if (f.base[c.in_slots[k]].t != want) return false;
  }
  return true;
}
static bool rest_ok(const Frame& f, const Code& c) {
  if (c.native_ops && f.S->depth >= f.S->max_depth) return false;
  for (const Code::MathGuard& g : c.math_guards) {
    Value v;
    if (g.kind == 2) {
      const Value& sv = f.base[g.idx];
      if (g.cell && sv.t != T_CELL) return false;
      v = g.cell ? static_cast<Cell*>(sv.o)->v : sv;
    } else if (g.kind == 0) {
      if (g.idx < 0 || static_cast<std::uint32_t>(g.idx) >= f.cl->nup || !f.cl->up[g.idx]) return false;
      v = f.cl->up[g.idx]->v;
    } else {
      v = f.S->globals->get_str(g.name);
      if (g.kind == 3) {
        if (v.t != T_TAB) return false;
        v = v.tab()->get_str(g.field);
      }
    }
    if (native_math_op(v) != g.op) return false;
  }
  return true;
}
static bool guard_ok(const Frame& f, const Code& c) { return kinds_ok(f, c) && rest_ok(f, c); }

// Whether the elements the code reads into locals are of the kind it reads them as, as far as the first element of each table (the
// first vararg) says: the test the code was made by (Gen::peek_kind). Not part of the guard: an element of another kind is a deopt
// in the code. It chooses between the versions.
static bool peeks_ok(const Frame& f, const Code& c) {
  for (const Code::Peek& p : c.peeks) {
    const Value* e = nullptr;
    if (p.slot < 0) {
      if (f.nva > 0) e = &f.va[0];
    } else {
      const Value& t = f.base[p.slot];
      if (t.t == T_TAB && t.tab()->asize > 0) e = &t.tab()->arr[0];
    }
    if (!e) continue;
    if (p.tab ? e->is_number() : e->t == T_TAB) return false;  // tables where numbers were read, or numbers where tables were
    if (!p.tab && e->is_number() && (e->t == T_FLT) != p.flt) return false;
  }
  return true;
}

// The versions of a loop's code (docs/notes/ast.md, "Versions"). The first is the one the tier holds; it owns the others. A loop's
// code is made for the kinds its live-ins and the elements it reads have when it is compiled, and a function called with other
// kinds (an array of floats after one of integers) is given another version rather than left to the interpreter: at most
// kMaxVersions, each made at an entry no version fits. The entry is then run by (in this order) a version whose guard holds and
// whose element kinds fit; a new version for this frame; a version whose guard holds (it deopts at the elements); or it is a guard
// miss. A count run keeps to the one version, whose bytes it accounts for.
constexpr std::size_t kMaxVersions = 4;

// A version made when a node of the loop had not settled (Code::traps) is stale once that node has: the code would leave at it
// again, and a version made now has the access compiled. A stale version is not entered again, and it is kept (an activation
// further up the stack may be running it), so the versions of a loop, stale ones included, are at most kMaxStaleVersions.
constexpr std::size_t kMaxStaleVersions = 16;
static bool stale(const Code& c) {
  for (Node* n : c.traps)
    if (jit_current(n) != n) return true;
  return false;
}

bool entry_ok(const Frame& f, const Code& c) {
  c.active = nullptr;
  const Code* loose = nullptr;  // a version whose guard holds, the elements aside
  std::size_t live = 0;
  for (std::size_t k = 0; k <= c.versions.size(); ++k) {
    const Code& v = k == 0 ? c : *c.versions[k - 1];
    if (stale(v)) continue;
    ++live;
    if (!guard_ok(f, v)) continue;
    if (peeks_ok(f, v)) {
      c.active = &v;
      return true;
    }
    if (!loose) loose = &v;
  }
  // A new version, when one can be made for this frame: the same slots hold numbers and tables as in the first version (a nil or a
  // string in a number's slot is the interpreter's), and what else its guard asks holds.
  bool can = c.loop && !count::enabled() && live < kMaxVersions && c.versions.size() < kMaxStaleVersions && c.version_failures < 2 && rest_ok(f, c);
  for (std::size_t k = 0; can && k < c.in_slots.size(); ++k) {
    Tag t = f.base[c.in_slots[k]].t;
    can = c.reg_tab[static_cast<std::size_t>(c.in_regs[k])] ? t == T_TAB : t == T_INT || t == T_FLT;
  }
  if (can) {
    std::string why;
    std::unique_ptr<Code> v = compile(c.loop, c.kind, f, why, c.tierup_arg, static_cast<int>(c.versions.size()) + 2);
    if (v && guard_ok(f, *v) && peeks_ok(f, *v)) {
      ++f.S->stats.jit_compiled;
      ++f.S->stats.jit_versions;
      c.versions.push_back(std::move(v));
      c.active = c.versions.back().get();
      return true;
    }
    ++c.version_failures;  // (refused for these kinds: an assignment would change a local's type, say)
  }
  if (loose) {
    c.active = loose;
    return true;
  }
  return false;
}

// The context of one run of the code (run() keeps it on its stack and stores its address in Code::ctx_reg): the frame; the error of a
// callee, which the code has left with; the value of a call whose kind was not the one the code expected.
struct JitCtx {
  Frame* f;
  std::exception_ptr err;
  Value cached;
  std::int64_t* gc_flag = nullptr;  // the word of REGS the code tests at its loop edges (Code::gc_word), or null: see "Safe points"
  // A slot of the interpreter's stack (a root of the collector) that holds the table the code made last (Code::tmp_root), or null:
  // a table made by a constructor is there from the moment it exists, whatever the code does with it next.
  Value* troot = nullptr;
};

// Safe points (docs/notes/ast.md, "JIT", "Allocation and safe points"). The collector runs only at safe points, and an allocation
// never collects (nfcast_core.cpp), so a helper that allocates for the code (jit_store_helper, a callee of jit_call_helper) needs
// nothing rooted. What the interpreter has and the code did not is the safe point at the end of each iteration (loop_edge). The code
// of a loop that can allocate has it at the same places: a test of the word Code::gc_word of REGS, which a helper sets when a safe
// point would collect (safepoint_due), and when it is set the code leaves through a SAFEPOINT site, run() runs the safe point and
// the code goes on. The flag only says "look": safepoint() decides. This marks it after something that may have allocated.
static inline void gc_mark(JitCtx* c) {
  if (c->gc_flag && safepoint_due(*c->f->S)) *c->gc_flag = 1;
}

// What the call helper returns (in RAX and RDX): the word of the result, and a status: 0 the result is the kind the code expects (or
// no kind is expected), 1 the callee raised an error (in the context), 2 the result is of another kind (in the context).
struct JitRet {
  std::int64_t w;
  std::int64_t st;
};

constexpr int kMaxCallArgs = 16;

// The call of the call node SITE by the compiled code: the N arguments are the words in ARGS (the bits of a float, for the arguments
// whose bit is set in FLAGS >> 8, and an integer for the others), the function is called as the interpreter calls it (jit_call_value).
// FLAGS & 3 is the kind the code expects of the result: 0 none, 1 an integer, 2 a float.
JitRet jit_call_helper(JitCtx* c, Node* site, const std::int64_t* args, std::int64_t n, std::int64_t flags) {
  Value av[kMaxCallArgs];
  try {
    for (std::int64_t k = 0; k < n; ++k) {
      if ((flags >> (8 + k)) & 1) {
        double d;
        std::memcpy(&d, &args[k], sizeof d);
        av[k] = Value::number(d);
      } else {
        av[k] = Value::integer(args[k]);
      }
    }
    Value r = jit_call_value(*c->f, site, av, static_cast<int>(n));
    gc_mark(c);  // the callee may have allocated: the interpreter's safe point at the end of this iteration would see it
    int want = static_cast<int>(flags & 3);
    if (want == 0) return JitRet{0, 0};
    if (want == 1 && r.t == T_INT) return JitRet{r.i, 0};
    if (want == 2 && r.t == T_FLT) {
      std::int64_t w;
      std::memcpy(&w, &r.d, sizeof w);
      return JitRet{w, 0};
    }
    c->cached = r;
    return JitRet{0, 2};
  } catch (...) {  // never unwind through the machine code: the error is raised by run(), once the code has left
    c->err = std::current_exception();
    return JitRet{0, 1};
  }
}

double word_double(std::int64_t w) {
  double d;
  std::memcpy(&d, &w, sizeof d);
  return d;
}

// The code stopped at the call S.node, whose result was not the kind the code expected (ctx.cached). The statement the call is in is
// finished by the interpreter with the call returning that value (CallReplay, which is in the frame F only), then the rest of the
// iteration (S.chain). Then the loop goes on in the interpreter from the next iteration: its state is that of the iteration after the
// one the call is in, as the code has it (for a for loop, from the registers the stub spilled).
// A FINISH site is the same without a call: the statement the code stopped in is run by the interpreter from its start.
int finish_call(Frame& f, const Code& c, const Code::Site& s, JitCtx& ctx, const std::int64_t* R, TierLoopState& st) {
  State& S = *f.S;
  const bool replay = s.kind == Code::Site::CALL;
  if (replay) ++S.stats.jit_call_mismatches;  // counted here, so that an error the replay raises is counted too
  TierLoopState next = st;
  bool last = false;  // the iteration the call is in is the last one of a for loop
  if (c.kind == TierLoopState::FOR_INT) {
    std::int64_t hi = R[c.state_regs[0]], hs = R[c.state_regs[2]];
    std::uint64_t hc = static_cast<std::uint64_t>(R[c.state_regs[1]]);
    last = hc == 0;  // NumForNode: `if (count-- == 0) break;`
    next.i = static_cast<std::int64_t>(static_cast<std::uint64_t>(hi) + static_cast<std::uint64_t>(hs));
    next.count = hc - 1;
    next.step = hs;
  } else if (c.kind == TierLoopState::FOR_FLT) {
    double idx = word_double(R[c.state_regs[0]]), limit = word_double(R[c.state_regs[1]]), step = word_double(R[c.state_regs[2]]);
    double nx = idx + step;  // the loop's increment, then its test after an iteration
    last = !(0 < step ? nx <= limit : limit <= nx);
    next.d = nx;
    next.limit = limit;
    next.dstep = step;
  }
  if (S.top + 2 >= S.stack_end) S.rt_error("stack overflow");
  Value* saved = S.top;
  *S.top++ = ctx.cached;  // rooted on the stack while the interpreter holds it
  CallReplay rp{&f, ctx.cached};
  Node* call = replay ? jit_current(s.node) : nullptr;
  if (call) jit_set_replay(call, &rp);
  if (c.count_rec && !s.seen.empty()) count_replayed(c, s.seen);
  bool stop = false;
  try {
    for (Node* n : s.chain) {
      int rc = jit_current(n)->exec(f);
      if (rc == C_BREAK) {
        stop = true;
        break;
      }
      if (rc == C_CONTINUE) break;  // the rest of the iteration is skipped; a repeat still tests its condition
    }
    if (!stop && c.kind == TierLoopState::REPEAT && c.until && jit_current(c.until)->eval(f).truthy()) stop = true;
  } catch (...) {
    if (call) jit_set_replay(call, nullptr);
    S.top = saved;
    throw;
  }
  if (call) jit_set_replay(call, nullptr);
  S.top = saved;
  if (stop) return kRunStop;
  // The end of the iteration, as the interpreter's loop node does it: the for loops check their count or their test after the
  // safe point of the edge (a float loop has it before the test, an integer loop only when it goes on), a while loop has it too.
  if (c.kind == TierLoopState::FOR_INT) {
    if (last) return kRunStop;
    st = next;
    loop_edge(f);
    return kRunGo;
  }
  if (c.kind == TierLoopState::FOR_FLT) {
    loop_edge(f);
    if (last) return kRunStop;
    st = next;
    return kRunGo;
  }
  loop_edge(f);
  return kRunGo;
}

int run(Frame& f, const Code& first, TierLoopState& st, std::uint64_t& bailouts) {
  const Code& c = first.active ? *first.active : first;  // the version entry_ok chose (the iteration count of the tier-up is the first's)
  std::int64_t small[64] = {0};
  std::vector<std::int64_t> big;
  std::int64_t* R = small;
  if (c.nregs > 64) {
    big.assign(static_cast<std::size_t>(c.nregs), 0);
    R = big.data();
  }
  JitCtx ctx{&f, nullptr, Value()};
  if (c.ctx_reg >= 0) R[c.ctx_reg] = static_cast<std::int64_t>(reinterpret_cast<std::intptr_t>(&ctx));
  if (c.base_reg >= 0) R[c.base_reg] = static_cast<std::int64_t>(reinterpret_cast<std::intptr_t>(f.base));
  // The root of the tables the code makes: one slot above the frame's, for as long as the code runs (the callees' frames and the
  // units the interpreter runs start above it, and an error that leaves run() gives it back).
  struct Root {
    State& S;
    Value* saved;
    ~Root() { S.top = saved; }
  } root{*f.S, f.S->top};
  if (c.tmp_root) {
    if (f.S->top + 2 >= f.S->stack_end) f.S->rt_error("stack overflow");
    ctx.troot = f.S->top;
    *f.S->top++ = Value();
  }
  if (c.gc_word >= 0) {
    ctx.gc_flag = &R[c.gc_word];
    gc_mark(&ctx);  // (with State::gc_stress: every edge is a safe point that collects)
  }
  for (std::size_t k = 0; k < c.in_slots.size(); ++k) R[c.in_regs[k]] = value_word(f.base[c.in_slots[k]]);
  if (c.kind == TierLoopState::FOR_INT) {
    R[c.state_regs[0]] = st.i;
    R[c.state_regs[1]] = static_cast<std::int64_t>(st.count);
    R[c.state_regs[2]] = st.step;
  } else if (c.kind == TierLoopState::FOR_FLT) {
    R[c.state_regs[0]] = value_word(Value::number(st.d));
    R[c.state_regs[1]] = value_word(Value::number(st.limit));
    R[c.state_regs[2]] = value_word(Value::number(st.dstep));
  }
  // The registers are the loop's state between the deopts: the interpreter's unit writes table elements and nothing else of the loop,
  // so REGS is still right after it, and the code goes on from the continuation with the words it had (the registers are reloaded from
  // REGS at every entry).
  if (c.tierup_word >= 0) R[c.tierup_word] = first.tierup_count;
  int entry = 0;
  for (;;) {
    int site = c.fn(R, entry);
    if (c.tierup_word >= 0) first.tierup_count = R[c.tierup_word];  // in memory always (never allocated), so REGS has it at every exit
    if (site == 0) break;
    if (site == kTierUpSite) {
      // The top of an iteration: the live-ins (but the tables, which the frame holds) go back to the frame, and ST is the state of the
      // iteration about to run. The locals the loop declares are not in scope there.
      for (std::size_t k = 0; k < c.in_slots.size(); ++k) {
        std::size_t r = static_cast<std::size_t>(c.in_regs[k]);
        if (!c.reg_tab[r]) f.base[c.in_slots[k]] = word_value(c.reg_float[r] != 0, R[c.in_regs[k]]);
      }
      if (c.kind == TierLoopState::FOR_INT) {
        st.i = R[c.state_regs[0]];
        st.count = static_cast<std::uint64_t>(R[c.state_regs[1]]);
        st.step = R[c.state_regs[2]];
      } else if (c.kind == TierLoopState::FOR_FLT) {
        st.d = word_double(R[c.state_regs[0]]);
        st.limit = word_double(R[c.state_regs[1]]);
        st.dstep = word_double(R[c.state_regs[2]]);
      }
      return kRunTierUp;
    }
    const Code::Site& s = c.sites[static_cast<std::size_t>(site - 1)];
    for (std::size_t k = 0; k < s.bail_slots.size(); ++k) {  // the locals of the site go back to the frame, as they are at the operation
      std::size_t r = static_cast<std::size_t>(s.bail_regs[k]);
      f.base[s.bail_slots[k]] = word_value(c.reg_float[r] != 0, R[s.bail_regs[k]]);
    }
    // An error a helper caught (a callee's, or the allocation's of a store that grows a table): the loop is left, as the
    // interpreter leaves it, with the locals as they were at the operation.
    if (ctx.err) std::rethrow_exception(ctx.err);
    if (s.kind == Code::Site::CALL) return finish_call(f, c, s, ctx, R, st);  // a result of another kind: the interpreter goes on from here
    if (s.kind == Code::Site::SAFEPOINT) {
      // A loop edge at which a safe point may collect. The frame holds every collectable value of the loop (each table local is
      // written to its slot when it is assigned: Gen::frame_store; the other words are numbers, or addresses of tables that no
      // statement reads again), and the locals were written back above for the one error a safe point raises ("not enough memory", under State::memory_limit), which leaves the loop here as it leaves the interpreter's.
      *ctx.gc_flag = 0;
      ++f.S->stats.jit_safepoints;
      safepoint(*f.S);
      gc_mark(&ctx);
      entry = s.entry;
      continue;
    }
    // (a node that had not settled is not a bailout: the loop is not given up for it, and its next version has the node compiled)
    if (!s.cold) ++bailouts;
    if (s.kind == Code::Site::FINISH) return finish_call(f, c, s, ctx, R, st);
    if (c.count_rec && (s.redo_lb || s.redo_sb)) count_redo(c, s.line, s.redo_lb, s.redo_sb);
    if (c.count_rec && !s.seen.empty()) count_replayed(c, s.seen);
    if (s.kind == Code::Site::STMT) {
      s.node->exec(f);
      entry = s.entry;
      gc_mark(&ctx);  // the unit may have allocated (a store that the interpreter made)
    } else if (s.kind == Code::Site::COND) {
      entry = s.node->eval(f).truthy() ? s.entry : s.entry_false;
      gc_mark(&ctx);
    } else {
      // The unit raises the error of its operation (the same message, at the same line: the operation sets the line before it raises).
      if (s.stmt) s.node->exec(f);
      else s.node->eval(f);
      f.S->rt_error("internal: the machine code stopped at an operation that did not raise its error");
    }
  }
  for (std::size_t k = 0; k < c.out_slots.size(); ++k) {
    std::size_t r = static_cast<std::size_t>(c.out_regs[k]);
    f.base[c.out_slots[k]] = word_value(c.reg_float[r] != 0, R[c.out_regs[k]]);
  }
  return 0;
}

#if NFCAST_JIT_X64
namespace {

// ---- the encoder --------------------------------------------------------------------------------------------------------------
enum { RAX = 0, RCX = 1, RDX = 2, RBX = 3, RSP = 4, RSI = 6, RDI = 7, R8 = 8, R9 = 9, R10 = 10, R11 = 11 };
// The condition codes of Jcc (0F 80+cc) and SETcc. Negating a condition flips the low bit: E/NE, L/GE, LE/G.
enum Cc {
  CC_O = 0x0, CC_B = 0x2, CC_AE = 0x3, CC_E = 0x4, CC_NE = 0x5, CC_BE = 0x6, CC_A = 0x7, CC_S = 0x8, CC_NS = 0x9, CC_P = 0xA,
  CC_L = 0xC, CC_GE = 0xD, CC_LE = 0xE, CC_G = 0xF
};

// The calls the code makes: each is a function of the interpreter, the one it computes the operation with, so the results are its
// results bit for bit. The double functions take their operands in xmm0 and xmm1 and return in xmm0.
double jit_pow(double x, double y) { return flt_pow(x, y); }
// The float `%` and `//` (flt_mod, and the floor of the quotient as arith_numbers computes it).
double jit_fmod(double x, double y) { return flt_mod(x, y); }
double jit_fidiv(double x, double y) { return std::floor(x / y); }
// The comparisons of an integer with a float, the interpreter's own (nfcast_tier_rt.h): the integer is the first argument (RDI), the
// float the second (XMM0), whichever side of the operator each of them is on. Results are 0 or 1.
std::int64_t jit_lt_if(std::int64_t i, double f) { return nfcr_lt_if(i, f); }  // i < f
std::int64_t jit_lt_fi(std::int64_t i, double f) { return nfcr_lt_fi(f, i); }  // f < i
std::int64_t jit_le_if(std::int64_t i, double f) { return nfcr_le_if(i, f); }  // i <= f
std::int64_t jit_le_fi(std::int64_t i, double f) { return nfcr_le_fi(f, i); }  // f <= i
std::int64_t jit_eq(std::int64_t i, double f) { return raw_equal(Value::integer(i), Value::number(f)) ? 1 : 0; }
// The limit of an integer numeric for loop with a float limit (nfcr_forlimit, as the interpreter's loop clips it): the limit, and RUNS
// = 0 when the loop does not run at all (the limit is beyond the range on the side the step moves away from).
struct JitLimit {
  std::int64_t limit;
  std::int64_t runs;
};
JitLimit jit_forlimit(double fl, std::int64_t step) {
  JitLimit r{0, 0};
  r.runs = nfcr_forlimit(fl, step, &r.limit);
  return r;
}

// The math library functions that are calls of libm in the interpreter too (nfcast_lib.cpp: m_sin and the others): the same calls.
double jit_sin(double x) { return std::sin(x); }
double jit_cos(double x) { return std::cos(x); }
double jit_tan(double x) { return std::tan(x); }
double jit_asin(double x) { return std::asin(x); }
double jit_acos(double x) { return std::acos(x); }
double jit_exp(double x) { return std::exp(x); }
double jit_log(double x) { return std::log(x); }
double jit_atan2(double y, double x) { return std::atan2(y, x); }
double jit_cfmod(double x, double y) { return std::fmod(x, y); }  // math.fmod of floats: C's fmod, not the `%` of jit_fmod

// A store `t[key] = v` that the code does not make in place (the key is not in 1..asize: an append, a store that grows the array
// part, a key of the hash part), for a table without a metatable: the interpreter's own store (SetIndexArr::put calls set_int for
// every integer key). V is its tag and its payload word. It may allocate, and that never collects; the safe point is the loop
// edge's (gc_mark). 1 when the allocation raised an error (in the context: run() raises it once the code has left), else 0.
std::int64_t jit_store_helper(JitCtx* c, Table* t, std::int64_t key, std::int64_t tag, std::int64_t payload) {
  State& S = *c->f->S;
  try {
    Value v;
    v.t = static_cast<Tag>(tag);
    v.i = payload;
    t->set_int(S, key, v);
  } catch (...) {
    c->err = std::current_exception();
    return 1;
  }
  ++S.stats.jit_grows;
  gc_mark(c);
  return 0;
}
// A table constructor (docs/notes/ast.md, "Tables made in the loop"): the table of the constructor node CTOR with the N values
// in VALS, built as the interpreter builds it (jit_table_build: the same allocation and stores, in the same order). The kind of
// value K is the nibble K of KINDS, a Tag: an integer, a float (its bits), a table (its address), or nil, false, true. The table is
// in the context's root before the helper returns. Null when the allocation raised an error (in the context).
constexpr int kMaxCtorItems = 16;
Table* jit_table_helper(JitCtx* c, Node* ctor, const std::int64_t* vals, std::int64_t n, std::int64_t kinds) {
  State& S = *c->f->S;
  try {
    alignas(Value) unsigned char raw[kMaxCtorItems * sizeof(Value)];  // (only the first N are made)
    Value* av = reinterpret_cast<Value*>(raw);
    for (std::int64_t k = 0; k < n; ++k) {
      Value* e = new (av + k) Value();
      e->t = static_cast<Tag>((kinds >> (4 * k)) & 15);
      e->i = e->t >= T_INT ? vals[k] : 0;
    }
    Table* t = jit_table_build(S, ctor, av);
    if (c->troot) *c->troot = Value::table(t);
    gc_mark(c);
    return t;
  } catch (...) {
    c->err = std::current_exception();
    return nullptr;
  }
}
// The value of the field NAME (an interned string) of T in its hash part, or null when the table has no such key: the lookup of
// the interpreter's FieldTab and SetFieldTab when their cached node is not the field's.
Value* jit_field_addr(Table* t, String* name) {
  long i = t->find_str(name);
  return i < 0 ? nullptr : &t->nodes[i].val;
}
// A store `t.name = v` to a table without a metatable whose field is absent or nil: the interpreter's own (SetFieldTab calls
// set_str). V is its tag and payload. It may allocate (see jit_store_helper). 1 when the allocation raised an error.
std::int64_t jit_setfield_helper(JitCtx* c, Table* t, String* name, std::int64_t tag, std::int64_t payload) {
  State& S = *c->f->S;
  try {
    Value v;
    v.t = static_cast<Tag>(tag);
    v.i = payload;
    t->set_str(S, name, v);
  } catch (...) {
    c->err = std::current_exception();
    return 1;
  }
  ++S.stats.jit_grows;
  gc_mark(c);
  return 0;
}
// `#t` of a table without a metatable whose array part ends in a nil: the interpreter's border.
std::int64_t jit_tab_len(const Table* t) { return t->length(); }

std::int64_t bits_of(double d) {
  std::int64_t w;
  std::memcpy(&w, &d, sizeof w);
  return w;
}

namespace x86 = qbeas::x86;
using x86::imm;
using x86::mem;
using x86::r32;
using x86::r64;
using x86::xmm;

// The instructions of the code, by their AT&T names (looked up once): the bytes come from the assembler's encoder.
struct Insns {
  x86::Mnemonic addl{"addl"}, addq{"addq"}, addsd{"addsd"}, andq{"andq"}, btcq{"btcq"}, btrq{"btrq"}, call{"call"}, cmpb{"cmpb"}, cmpl{"cmpl"}, cmpq{"cmpq"}, cqto{"cqto"},
      cvtsi2sdq{"cvtsi2sdq"}, cvttsd2siq{"cvttsd2siq"}, cmovlq{"cmovlq"}, cmovgq{"cmovgq"}, maxsd{"maxsd"}, minsd{"minsd"}, divq{"divq"}, divsd{"divsd"}, idivq{"idivq"}, imulq{"imulq"}, leaq{"leaq"}, movabsq{"movabsq"}, movb{"movb"},
      movl{"movl"}, movq{"movq"}, movzbl{"movzbl"}, mulsd{"mulsd"}, negq{"negq"}, notq{"notq"}, orq{"orq"}, pop{"popq"}, push{"pushq"},
      ret{"ret"}, sarq{"sarq"}, shlq{"shlq"}, shrq{"shrq"}, sqrtsd{"sqrtsd"}, subq{"subq"}, subsd{"subsd"}, testl{"testl"}, testq{"testq"},
      ucomisd{"ucomisd"}, xorl{"xorl"}, xorps{"xorps"}, xorq{"xorq"};
};
using Operands = std::vector<x86::Op>;
static const Insns& insns() {
  static const Insns t;
  return t;
}

class Asm {
 public:
  const Insns& in = insns();
  std::vector<std::uint8_t> b;
  // For the readers of the code (Code::insn_starts and pc_lines, the profiler of nfcast_jitprof.cpp): the offset of every instruction
  // emitted, and the source line of the code from each offset on. Every helper that begins an instruction calls mark() before its
  // first byte (put() does). The code holds no data, so the marks
  // split it into instructions exactly; nothing else reads them, and the bytes are the same with or without them.
  std::vector<std::uint32_t> starts;
  std::vector<Code::PcLine> lines;
  void mark() {
    std::uint32_t at = static_cast<std::uint32_t>(b.size());
    if (starts.empty() || starts.back() != at) starts.push_back(at);
  }
  void at_line(int line) {  // the code emitted from here on is LINE's
    std::uint32_t at = static_cast<std::uint32_t>(b.size());
    if (!lines.empty() && lines.back().line == line) return;
    if (!lines.empty() && lines.back().pc == at) lines.back().line = line;
    else lines.push_back(Code::PcLine{at, line});
    if (lines.size() >= 2 && lines[lines.size() - 2].line == lines.back().line) lines.pop_back();
  }

  // For the counters: the instruction emitted next reads LB and writes SB bytes of guest data (a table element, a global) each time
  // it runs, the sizes the interpreters' line counts use. It changes no code.
  struct Access {
    std::uint32_t at, lb, sb, dup_lb;
  };
  std::vector<Access> accesses;
  void access(std::uint32_t lb, std::uint32_t sb, std::uint32_t dup_lb = 0) {
    accesses.push_back(Access{static_cast<std::uint32_t>(b.size()), lb, sb, dup_lb});
  }

  int label() {
    labels_.push_back(-1);
    return static_cast<int>(labels_.size()) - 1;
  }
  void bind(int l) {
    // A jump to L that is the last instruction (other labels may have been bound after it) goes to the next one: it is taken out (its
    // fix, its mark, and the lines from it on, so the code from here on keeps the line it was given last), and the labels bound after
    // it move back to its start, which is now here.
    bool after_jmp = jmp_label_ >= 0 && jmp_at_ + 5 == b.size();
    if (after_jmp && jmp_label_ == l && !fixes_.empty() && fixes_.back().label == l && fixes_.back().at == jmp_at_ + 1) {
      fixes_.pop_back();
      for (long& at : labels_)
        if (at == static_cast<long>(b.size())) at = static_cast<long>(jmp_at_);
      b.resize(jmp_at_);
      if (!starts.empty() && starts.back() == jmp_at_) starts.pop_back();
      if (!lines.empty() && lines.back().pc >= jmp_at_) {
        int line = lines.back().line;
        while (!lines.empty() && lines.back().pc >= jmp_at_) lines.pop_back();
        at_line(line);
      }
      ++jumps_dropped_;
      after_jmp = false;
    }
    if (!after_jmp) jmp_label_ = -1;
    // Code may jump here: the next load must not rely on what was stored before unless no jump lands on L (see load).
    labels_[static_cast<std::size_t>(l)] = static_cast<long>(b.size());
  }
  // The labels a jump lands on (in the fixes, the deopt entries' dispatch included), as the first pass found them: see load.
  std::vector<bool> targets() const {
    std::vector<bool> t(labels_.size(), false);
    for (const Fix& f : fixes_) t[static_cast<std::size_t>(f.label)] = true;
    return t;
  }
  void set_targets(const std::vector<bool>& t) { targets_ = t; }
  // Whether every reload left out across a label (see load) was right: no jump of this pass lands on those labels.
  bool reloads_ok() const {
    std::vector<bool> t = targets();
    for (int l : crossed_)
      if (t[static_cast<std::size_t>(l)]) return false;
    return true;
  }
  int reloads_dropped() const { return reloads_dropped_; }
  int jumps_dropped() const { return jumps_dropped_; }
  void jmp(int l) {
    mark();
    jmp_at_ = b.size();
    b.push_back(0xE9);
    rel32(l);
    jmp_label_ = l;
  }
  void jcc(int cc, int l) {
    mark();
    b.push_back(0x0F);
    b.push_back(static_cast<std::uint8_t>(0x80 | cc));
    rel32(l);
  }
  void push_rax() { put(in.push, {r64(RAX)}); ++pushes_; }
  void pop_rax() { put(in.pop, {r64(RAX)}); --pushes_; }
  void pop_rcx() { put(in.pop, {r64(RCX)}); --pushes_; }
  void reserve(int n) { put(in.subq, {imm(8 * n), r64(RSP)}); pushes_ += n; }  // sub rsp, 8 * n: the stack area of the arguments of a call (counted as pushes)
  void release(int n) { add_rsp(n); pushes_ -= n; }  // add rsp, 8 * n
  void store_arg(int k) { put(in.movq, {r64(RAX), mem(RSP, 8 * k)}); }  // mov [rsp + 8 * k], rax
  // The values pushed by the code emitted so far and not yet popped: a deopt drops them before it leaves the loop.
  int pushes() const { return pushes_; }
  // The registers the prologue pushed (see set_phys): with the pushes, they decide the alignment of the stack for a call.
  int saved_count() const { return static_cast<int>(saved_.size()); }
  void add_rsp(int n) { put(in.addq, {imm(8 * n), r64(RSP)}); }  // add rsp, 8 * n
  // REG = word K and word K = REG (REG is RAX, RCX or RDX): a memory access in REGS, or a register move when K is allocated.
  // A load of the word the instruction just before stored from the same register is left out: REG holds it already (`s = s + i`
  // then `if s > ...` stored s from RAX and read it back into RAX). Only when nothing was emitted since the store and no path reaches
  // the load without passing the store: every jump lands on a label (a deopt's re-entry too, through the dispatch at the end), so
  // either no label was bound since, or none of those bound is a target. A label is bound before the jumps to it are all emitted
  // (a loop's back edge, an entry made by a later site), so the targets are the first pass's (set_targets): the label numbers are
  // the same in both passes, the allocation changes no control flow. The labels crossed are kept, and compile checks them against
  // this pass's own jumps (reloads_ok), generating the code again without crossing any if one is a target after all. The reference
  // is still counted (note), so the allocation is the same.
  void load(int reg, int k) {
    note(k);
    if (stored_k_ == k && stored_reg_ == reg && stored_end_ == b.size()) {
      std::vector<int> here;  // the labels bound here
      for (std::size_t l = 0; l < labels_.size(); ++l)
        if (labels_[l] == static_cast<long>(b.size())) here.push_back(static_cast<int>(l));
      bool any_target = false;
      for (int l : here)
        if (static_cast<std::size_t>(l) >= targets_.size() || targets_[static_cast<std::size_t>(l)]) any_target = true;
      if (!any_target) {
        crossed_.insert(crossed_.end(), here.begin(), here.end());
        if (!here.empty()) ++reloads_dropped_;
        return;
      }
    }
    int p = phys_of(k);
    if (p >= 0) mov_rr(reg, p);
    else put(in.movq, {mem(RBX, 8 * k), r64(reg)});
  }
  void store(int k, int reg) {
    note(k);
    int p = phys_of(k);
    if (p >= 0) mov_rr(p, reg);
    else put(in.movq, {r64(reg), mem(RBX, 8 * k)});
    stored_k_ = k;
    stored_reg_ = reg;
    stored_end_ = b.size();
  }
  // The allocation: PHYS[k] is the register (R12-R15) word k lives in, or -1 for memory. The registers in use are saved at the entry.
  void set_phys(const std::vector<int>& phys) {
    phys_ = phys;
    saved_.clear();
    for (int p : phys)
      if (p >= 0 && std::find(saved_.begin(), saved_.end(), p) == saved_.end()) saved_.push_back(p);
    std::sort(saved_.begin(), saved_.end());
  }
  int phys_of(int k) const { return k >= 0 && k < static_cast<int>(phys_.size()) ? phys_[static_cast<std::size_t>(k)] : -1; }
  // The loop nesting of the code being emitted, and the references to each word weighted by it (the allocation's priorities).
  void enter_loop() { ++depth_; }
  void leave_loop() { --depth_; }
  const std::vector<long>& refs() const { return refs_; }
  // mov REG, V: the sign-extended imm32 form when V fits, else the imm64 one.
  void mov_imm(int reg, std::int64_t v) { put(v >= INT32_MIN && v <= INT32_MAX ? in.movq : in.movabsq, {imm(v), r64(reg)}); }
  // ---- table elements (the Table of nfcast.hpp): their memory is read and written at the interpreter's offsets. The bases are RDX and
  // RCX, and R8-R10 hold the values in between; no call is made while they hold anything.
  void load32_mem(int reg, int base, std::int32_t disp) { put(in.movl, {mem(base, disp), r32(reg)}); }  // mov r32, [base+disp]
  void load64_mem(int reg, int base, std::int32_t disp) { put(in.movq, {mem(base, disp), r64(reg)}); }  // mov r64, [base+disp]
  void store64_mem(int base, std::int32_t disp, int reg) { put(in.movq, {r64(reg), mem(base, disp)}); }  // mov [base+disp], r64
  void store8_mem(int base, std::int32_t disp, int reg) { put(in.movb, {x86::r8(reg), mem(base, disp)}); }  // mov byte [base+disp], r8
  void store8_imm_mem(int base, std::int32_t disp, std::uint8_t v) { put(in.movb, {imm(v), mem(base, disp)}); }  // mov byte [base+disp], imm8
  void cmp64_mem_imm0(int base, std::int32_t disp) { put(in.cmpq, {imm(0), mem(base, disp)}); }  // cmp qword [base+disp], 0
  void movzx_eax_mem8(int base) { put(in.movzbl, {mem(base), r32(RAX)}); }  // movzx eax, byte [base] (base RCX or RDX)
  void cmp_eax_imm8(std::uint8_t v) { put(in.cmpl, {imm(static_cast<std::int8_t>(v)), r32(RAX)}); }
  void test_eax_eax() { put(in.testl, {r32(RAX), r32(RAX)}); }
  void movzx_r32_mem8(int reg, int base, std::int32_t disp) { put(in.movzbl, {mem(base, disp), r32(reg)}); }  // movzx r32, byte [base+disp]
  void test_r32(int reg) { put(in.testl, {r32(reg), r32(reg)}); }
  void cmp_r32_mem(int reg, int base, std::int32_t disp) { put(in.cmpl, {mem(base, disp), r32(reg)}); }  // flags of r32 - dword [base+disp]
  void cmp32_mem_imm0(int base, std::int32_t disp) { put(in.cmpl, {imm(0), mem(base, disp)}); }  // cmp dword [base+disp], 0
  void inc32_mem(int base, std::int32_t disp) { put(in.addl, {imm(1), mem(base, disp)}); }  // add dword [base+disp], 1
  void cmp_rr(int x, int y) { put(in.cmpq, {r64(y), r64(x)}); }  // flags of X - Y (64-bit)
  // ---- fields (the hash part's nodes) and the frame's slots
  void cmp32_mem_imm(int base, std::int32_t disp, std::int32_t v) { put(in.cmpl, {imm(v), mem(base, disp)}); }  // flags of dword [base+disp] - v
  void cmp8_mem_imm(int base, std::int32_t disp, std::uint8_t v) { put(in.cmpb, {imm(static_cast<std::int8_t>(v)), mem(base, disp)}); }  // flags of byte [base+disp] - v
  void cmp_r64_mem(int reg, int base, std::int32_t disp) { put(in.cmpq, {mem(base, disp), r64(reg)}); }  // flags of r64 - qword [base+disp]
  void add_r_imm32(int r, std::int32_t v) { put(in.addq, {imm(v), r64(r)}); }  // r += v (64-bit)
  void load_rsp(int reg, int k) { put(in.movq, {mem(RSP, 8 * k), r64(reg)}); }  // mov r64, [rsp + 8 * k]: a value pushed, left where it is
  void test_rr(int x) { put(in.testq, {r64(x), r64(x)}); }
  void add_rr(int dst, int src) { put(in.addq, {r64(src), r64(dst)}); }  // dst += src (64-bit)
  void sub_r_imm8(int r, std::uint8_t v) { put(in.subq, {imm(static_cast<std::int8_t>(v)), r64(r)}); }  // r -= imm8 (64-bit)
  void shl_r_imm8(int r, std::uint8_t v) { put(in.shlq, {imm(v), r64(r)}); }  // r <<= imm8 (64-bit)
  // the entry number the code is entered with (the second argument, ESI)
  void cmp_esi_imm32(std::uint32_t v) { put(in.cmpl, {imm(static_cast<std::int32_t>(v)), r32(RSI)}); }
  void add_rax_rcx() { put(in.addq, {r64(RCX), r64(RAX)}); }  // add rax, rcx
  void sub_rax_rcx() { put(in.subq, {r64(RCX), r64(RAX)}); }  // sub rax, rcx
  void imul_rax_rcx() { put(in.imulq, {r64(RCX), r64(RAX)}); }
  void neg_rax() { put(in.negq, {r64(RAX)}); }
  void mov_rcx_rax() { mov_rr(RCX, RAX); }  // mov rcx, rax
  void cmp_rax_rcx() { cmp_rr(RAX, RCX); }  // cmp rax, rcx (flags of rax - rcx)
  void cmp_rax_0() { put(in.cmpq, {imm(0), r64(RAX)}); }
  void sub_rax_1() { put(in.subq, {imm(1), r64(RAX)}); }
  void and_rax_rcx() { put(in.andq, {r64(RCX), r64(RAX)}); }  // and rax, rcx
  void or_rax_rcx() { put(in.orq, {r64(RCX), r64(RAX)}); }  // or rax, rcx
  void xor_rax_rcx() { put(in.xorq, {r64(RCX), r64(RAX)}); }  // xor rax, rcx
  void not_rax() { put(in.notq, {r64(RAX)}); }  // not rax (the bitwise ~)
  // RAX = RAX shifted by the count in RCX, as the interpreter's shift_left (nfcr_shl): a count of 64 or more, or of -64 or less,
  // gives 0, a positive count shifts left, a negative one shifts right logically. RIGHT: the count is negated first (a >> b is
  // a << -b, with the negation wrapping as the interpreter's 0 - b does). Uses RAX and RCX only.
  void shift_rax_rcx(bool right) {
    int zero = label(), neg = label(), done = label();
    if (right) neg_rcx();
    put(in.cmpq, {imm(64), r64(RCX)});
    jcc(CC_GE, zero);
    put(in.cmpq, {imm(-64), r64(RCX)});
    jcc(CC_LE, zero);
    test_rcx_rcx();
    jcc(CC_S, neg);
    put(in.shlq, {x86::r8(RCX), r64(RAX)});
    jmp(done);
    bind(neg);
    neg_rcx();
    put(in.shrq, {x86::r8(RCX), r64(RAX)});
    jmp(done);
    bind(zero);
    xor_eax_eax();
    bind(done);
  }
  // `x ~>> y` (nfcr_sar): a count of 63 or more fills with the sign (sar by 63), a negative one shifts left (0 from 64 on).
  void sar_rax_rcx() {
    int neg = label(), zero = label(), big = label(), done = label();
    test_rcx_rcx();
    jcc(CC_S, neg);
    put(in.cmpq, {imm(63), r64(RCX)});
    jcc(CC_G, big);
    bind(done);                       // (the sar below is shared: rcx in 0..63)
    put(in.sarq, {x86::r8(RCX), r64(RAX)});
    int out = label();
    jmp(out);
    bind(big);
    put(in.movl, {imm(63), r32(RCX)});
    jmp(done);
    bind(neg);
    neg_rcx();
    put(in.cmpq, {imm(64), r64(RCX)});
    jcc(CC_GE, zero);
    test_rcx_rcx();  // (-INT64_MIN is itself)
    jcc(CC_S, zero);
    put(in.shlq, {x86::r8(RCX), r64(RAX)});
    jmp(out);
    bind(zero);
    xor_eax_eax();
    bind(out);
  }
  void neg_rcx() { put(in.negq, {r64(RCX)}); }  // neg rcx
  void xor_edx_edx() { put(in.xorl, {r32(RDX), r32(RDX)}); }
  void div_rcx() { put(in.divq, {r64(RCX)}); }  // unsigned rdx:rax / rcx, quotient in rax
  // Floor division and modulo (Gen::floordiv): the signed forms and the tests they use.
  void test_rcx_rcx() { put(in.testq, {r64(RCX), r64(RCX)}); }
  void test_rax_rax() { put(in.testq, {r64(RAX), r64(RAX)}); }
  void test_rdx_rdx() { put(in.testq, {r64(RDX), r64(RDX)}); }
  void cmp_rcx_m1() { put(in.cmpq, {imm(-1), r64(RCX)}); }  // cmp rcx, -1
  void xor_eax_eax() { put(in.xorl, {r32(RAX), r32(RAX)}); }
  void cqo() { put(in.cqto, {}); }  // rdx = the sign of rax
  void idiv_rcx() { put(in.idivq, {r64(RCX)}); }  // signed rdx:rax / rcx: quotient in rax, remainder in rdx
  void xor_rdx_rcx() { put(in.xorq, {r64(RCX), r64(RDX)}); }
  void mov_rdx_rax() { mov_rr(RDX, RAX); }
  void mov_rax_rdx() { mov_rr(RAX, RDX); }
  void mov_eax_imm(std::uint32_t v) { put(in.movl, {imm(v), r32(RAX)}); }  // mov eax, imm32 (zero-extends)
  // ---- floats (SSE2): the operands are in xmm0 and xmm1, the bits of a float in RAX or RCX ----
  void movq_x_r(int x, int r) { put(in.movq, {r64(r), xmm(x)}); }  // movq xmmX, r64
  void movq_r_x(int r, int x) { put(in.movq, {xmm(x), r64(r)}); }  // movq r64, xmmX
  void cvtsi2sd(int x, int r) { put(in.cvtsi2sdq, {r64(r), xmm(x)}); }  // the integer r64 as a double
  void sd_op(const x86::Mnemonic& op, int dst, int src) { put(op, {xmm(src), xmm(dst)}); }  // in.addsd, in.sqrtsd, ...
  void ucomisd(int x, int y) { put(in.ucomisd, {xmm(y), xmm(x)}); }  // flags of xmmX against xmmY
  void cvttsd2si(int r, int x) { put(in.cvttsd2siq, {xmm(x), r64(r)}); }  // the double xmmX truncated to r64 (INT64_MIN when it does not fit)
  void cmp_rax_1() { put(in.cmpq, {imm(1), r64(RAX)}); }  // overflows exactly when RAX is INT64_MIN
  void add_rax_1() { put(in.addq, {imm(1), r64(RAX)}); }
  void cmovl_rax_rcx() { put(in.cmovlq, {r64(RCX), r64(RAX)}); }  // rax = rcx when the flags say less
  void cmovg_rax_rcx() { put(in.cmovgq, {r64(RCX), r64(RAX)}); }  // rax = rcx when the flags say greater
  void btc_rax_63() { put(in.btcq, {imm(63), r64(RAX)}); }  // flip the sign bit (the unary minus of a float)
  void btr_rax_63() { put(in.btrq, {imm(63), r64(RAX)}); }  // clear the sign bit (math.abs of a float)
  // A call of the absolute address FN (through RAX, which holds nothing the caller needs: the operands are in xmm0 and xmm1).
  void call_abs(std::uintptr_t fn) {
    mov_imm(RAX, static_cast<std::int64_t>(fn));
    put(in.call, {x86::indirect(r64(RAX))});
  }
  void mov_rr_pub(int dst, int src) { mov_rr(dst, src); }  // mov DST, SRC (64-bit)
  void zero_x(int x) { put(in.xorps, {xmm(x), xmm(x)}); }  // xorps xmmX, xmmX: +0.0 in xmmX
  void sub_rsp_8() { put(in.subq, {imm(8), r64(RSP)}); }
  void add_rsp_8() { add_rsp(1); }
  void prologue() {  // push rbx; mov rbx, rdi; push the registers in use; load every allocated word into its register
    push_r(RBX);
    mov_rr(RBX, RDI);
    for (int r : saved_) push_r(r);
    for (std::size_t k = 0; k < phys_.size(); ++k)
      if (phys_[k] >= 0) put(in.movq, {mem(RBX, 8 * static_cast<int>(k)), r64(phys_[k])});
  }
  // The write-back of an allocated word K to REGS (a word in memory is already there). The loop's exits call this, then epilogue().
  void spill(int k) {
    int p = phys_of(k);
    if (p >= 0) put(in.movq, {r64(p), mem(RBX, 8 * k)});
  }
  void epilogue() {  // a normal exit: eax = 0 (no deopt), then the restore below
    xor_eax_eax();
    restore_ret();
  }
  void restore_ret() {  // pop the registers in use; pop rbx; ret (EAX is the result: 0, or the deopt site)
    for (std::size_t i = saved_.size(); i-- > 0;) pop_r(saved_[i]);
    pop_r(RBX);
    put(in.ret, {});
  }

  // The tier-up counter, word K of REGS (in memory: it is never allocated, these do not count as references): add 1, and compare it
  // with V (signed).
  void add_word_1(int k) { put(in.addq, {imm(1), mem(RBX, 8 * k)}); }
  void cmp_word_imm32(int k, std::int32_t v) { put(in.cmpq, {imm(v), mem(RBX, 8 * k)}); }
  // For the counters (add_counters): where each label is bound, and the rel32 fields with their labels.
  const std::vector<long>& label_offsets() const { return labels_; }
  std::vector<std::pair<std::size_t, int>> fix_list() const {
    std::vector<std::pair<std::size_t, int>> v;
    for (const Fix& f : fixes_) v.emplace_back(f.at, f.label);
    return v;
  }

  // Patches the rel32 fields; false when a label was used and never bound.
  bool finish() {
    for (const Fix& f : fixes_) {
      long target = labels_[static_cast<std::size_t>(f.label)];
      if (target < 0) return false;
      long rel = target - static_cast<long>(f.at + 4);
      for (int k = 0; k < 4; ++k) b[f.at + static_cast<std::size_t>(k)] = static_cast<std::uint8_t>((rel >> (8 * k)) & 0xFF);
    }
    return true;
  }

 private:
  struct Fix {
    std::size_t at;
    int label;
  };
  std::vector<long> labels_;
  std::vector<Fix> fixes_;
  std::vector<int> phys_;       // word -> register, see set_phys
  std::vector<int> saved_;      // the registers in use, ascending: saved at the entry, restored at the exit
  std::vector<long> refs_;      // word -> references (weighted by the loop depth) in the code emitted so far
  int depth_ = 0;
  int pushes_ = 0;              // see pushes()
  // The last store (word, register, and the end of its instruction), the targets of the first pass and the labels a load was left
  // out across: see load. The last jump (its start and label): see bind.
  int stored_k_ = -1, stored_reg_ = -1;
  std::size_t stored_end_ = static_cast<std::size_t>(-1);
  std::vector<bool> targets_;
  std::vector<int> crossed_;
  int reloads_dropped_ = 0, jumps_dropped_ = 0;
  std::size_t jmp_at_ = static_cast<std::size_t>(-1);
  int jmp_label_ = -1;

  void note(int k) {
    if (static_cast<std::size_t>(k) >= refs_.size()) refs_.resize(static_cast<std::size_t>(k) + 1, 0);
    refs_[static_cast<std::size_t>(k)] += 1L << (3 * depth_ < 40 ? 3 * depth_ : 40);
  }
  void push_r(int r) { put(in.push, {r64(r)}); }
  void pop_r(int r) { put(in.pop, {r64(r)}); }
  // mov DST, SRC (64-bit, both registers; DST is RAX, RCX, RDX or R12-R15).
  void mov_rr(int dst, int src) { put(in.movq, {r64(src), r64(dst)}); }
  // one instruction, its operands in AT&T order (the destination last)
  void put(const x86::Mnemonic& m, std::initializer_list<x86::Op> operands) {
    mark();
    x86::encode(b, m, operands);
  }
  void u32(std::uint32_t x) {
    for (int k = 0; k < 4; ++k) b.push_back(static_cast<std::uint8_t>((x >> (8 * k)) & 0xFF));
  }
  void rel32(int l) {
    fixes_.push_back(Fix{b.size(), l});
    u32(0);
  }
};

// The fields of a Table the code reads and writes (nfcast.hpp): the array part, its size, the metatable, and the cache of absent metamethods.
// (Table derives from GCObject and both hold fields, so it is not standard layout: its offsets are taken from the address of each field
// in a table's memory, which is only named here, never read.)
struct TableOffsets {
  std::int32_t arr, asize, meta, absent, acap, hused, nodes, hcap;
};
static TableOffsets table_offsets() {
  alignas(Table) static unsigned char mem[sizeof(Table)];
  Table* t = reinterpret_cast<Table*>(mem);
  const unsigned char* base = mem;
  auto at = [base](const void* p) { return static_cast<std::int32_t>(static_cast<const unsigned char*>(p) - base); };
  return TableOffsets{at(&t->arr), at(&t->asize), at(&t->meta), at(&t->absent), at(&t->acap), at(&t->hused), at(&t->nodes), at(&t->hcap)};
}
static const TableOffsets kTableOff = table_offsets();
// The same for the frame's extra arguments (a named vararg read, K_VAINDEX): Frame::va and Frame::nva. The run's context (JitCtx) has
// the frame's address first.
struct FrameOffsets {
  std::int32_t va, nva;
};
static FrameOffsets frame_offsets() {
  alignas(Frame) static unsigned char mem[sizeof(Frame)];
  Frame* f = reinterpret_cast<Frame*>(mem);
  const unsigned char* base = mem;
  auto at = [base](const void* p) { return static_cast<std::int32_t>(static_cast<const unsigned char*>(p) - base); };
  return FrameOffsets{at(&f->va), at(&f->nva)};
}
static const FrameOffsets kFrameOff = frame_offsets();

// The layout of a Value the code reads and writes: 16 bytes, the tag (one byte) at 0 and the payload at 8. Checked, so that the code is
// refused rather than wrong on a build that lays a Value out otherwise.
static bool value_layout_ok() {
  alignas(Value) static unsigned char mem[sizeof(Value)];
  Value* v = reinterpret_cast<Value*>(mem);
  const unsigned char* base = mem;
  const unsigned char* tag = reinterpret_cast<const unsigned char*>(&v->t);
  const unsigned char* pay = reinterpret_cast<const unsigned char*>(&v->i);
  // A node of the hash part: the key, then the value (the fields are read at these offsets).
  alignas(TNode) static unsigned char nmem[sizeof(TNode)];
  TNode* nd = reinterpret_cast<TNode*>(nmem);
  bool node_ok = sizeof(TNode) == 32 && reinterpret_cast<const unsigned char*>(&nd->key) == nmem &&
                 reinterpret_cast<const unsigned char*>(&nd->val) == nmem + 16;
  return sizeof(Value) == 16 && tag == base && pay == base + 8 && sizeof(Tag) == 1 && node_ok;
}

// The type of a register or a value: an integer, or a float (the bits in the word).
enum { TY_INT = 0, TY_FLT = 1, TY_NONE = -1 };

// ---- the code generator -------------------------------------------------------------------------------------------------------
// Walks the loop through the tier's view. Every function returns false (or TY_NONE) once the loop is refused (`why` says why; the
// first reason is kept).
struct Gen {
  Asm a;
  bool ok = true;
  std::string why;
  int nregs = 0;
  std::vector<char> flt;        // per register: 1 when it holds a float (see Code::reg_float)
  const Frame* fr = nullptr;    // the frame the loop is compiled in: the types of the live-ins are the types of their values
  std::set<int> declared;       // slots a local of the loop declares (anywhere in it): not live-ins
  std::set<int> seen;           // of those, the ones whose declaration has been passed in the text
  std::map<int, int> reg_of;    // frame slot -> register
  std::vector<int> in_slots, in_regs;  // the live-ins, in the order they were first used
  std::set<int> written;        // the live-ins the loop assigns
  std::vector<int> breaks;      // the exits of the enclosing loops
  std::vector<int> conts;       // where a `continue` goes in each (the end of its body: the condition, or the increment of a for)
  std::vector<char> tab;        // per register: 1 when it holds a live-in table (see Code::reg_tab)
  // The units being generated, innermost last: a statement, a condition or an expression that the interpreter runs when its operation
  // leaves the code (see Code::Site). A statement unit continues at CONT, the label after it; a condition unit at ENTRY_T or ENTRY_F
  // (the entries of its two truth values, made when a site needs them: their stubs jump to TARGET or FALL, the branch's jump and the
  // code after it).
  enum { U_EXPR = 0, U_STMT = 1, U_COND = 2 };
  struct Unit {
    Node* node = nullptr;
    int kind = U_EXPR;
    int cont = -1;
    int entry = 0;                // U_STMT: the entry number of CONT, 0 until a site needs it
    int target = -1, fall = -1;   // U_COND: the branch's jump target and the label after its code
    int jump_if = 0;              // U_COND: the truth value that jumps to TARGET
    int entry_t = 0, entry_f = 0; // U_COND: the entry numbers, 0 until a site needs them
    bool called = false;          // a call was emitted in the unit: an operation after it cannot be deopted (it would run the call again)
    // For the counters: the bytes of the accesses emitted so far (the nested units' too), and per deopt site of this unit the bytes
    // emitted before it.
    std::uint32_t lb = 0, sb = 0;
    std::size_t log_at = 0;  // where the unit's accesses start in LOG
    struct Deopt {
      std::size_t site;
      std::uint32_t lb, sb;
    };
    std::vector<Deopt> deopts;
  };
  std::vector<Unit> units;
  std::vector<Code::Site> sites;  // SITES[k - 1] is the site numbered k (the value the code leaves with in EAX)
  std::vector<int> stubs;         // STUBS[k - 1] the label of its stub, bound at the end of top_level
  std::vector<int> entries;       // ENTRIES[e - 1] the label the code continues at when it is entered with e (see Code::Site)
  struct CondStub {
    int label, target;
  };
  std::vector<CondStub> cond_stubs;  // the stubs of the entries of the condition units: a jump to TARGET
  bool tab_ok = false;          // a table element may be read here: in a condition, or in a store to a table (see index_value)
  // The calls (docs/notes/ast.md, "The calls"). LEVELS are the blocks being generated, innermost last: the statements of each (KIDS),
  // the one being generated (IDX), and the calls in it so far (one statement has at most one call). A call that stops the code is
  // finished by the interpreter from the statement it is in, so it needs the rest of each block, which these give.
  struct Level {
    const std::vector<Node*>* kids;
    std::size_t idx;
    int calls;
    std::size_t log0 = 0, log_at = 0;  // in LOG: where the block's accesses start, and those of the statement being generated
    int done_calls = 0;  // of CALLS, those whose call has been emitted (the others are still computing their arguments)
  };
  std::vector<Level> levels;
  int inner_loops = 0;          // loops entered inside the loop being compiled (their statements are not in the subset for calls)
  int args_depth = 0;           // the arguments of a call are generated (no call may be among them)
  int ctx_word = -1;            // the word that holds the address of the run's context (Code::ctx_reg), made by the first call
  // The tier-up (Code::tierup_word): the threshold (0: none), the word, the label of its exit stub, and whether the check is emitted
  // (once: at the top of the loop that is taken over, whose top is bound before any nested loop's).
  std::int64_t tierup = 0;
  int tierup_word = -1, tierup_stub = -1;
  bool tierup_done = false;
  // At the top of an iteration of the loop taken over: count it, and leave when the count reaches the threshold. The flags are dead
  // here (the code of a loop's body sets them before it reads them), and nothing is pushed.
  bool tierup_check() {
    if (tierup <= 0 || tierup_done) return true;
    tierup_done = true;
    if (a.pushes() != 0) return fail("internal: values pushed at the top of the loop");
    tierup_word = new_reg(false);
    tierup_stub = a.label();
    a.add_word_1(tierup_word);
    a.cmp_word_imm32(tierup_word, static_cast<std::int32_t>(tierup < INT32_MAX ? tierup : INT32_MAX));
    a.jcc(CC_GE, tierup_stub);
    return true;
  }
  // Safe points (see gc_mark). MAY_ALLOC: the loop has a statement that can allocate (collect() finds a table store or a call).
  // GROW_OK: a store outside the array part is made by the helper (off in a count run, which keeps the deopt and its accounting).
  // GC_WORD: the word the edges test (Code::gc_word; in memory always, its tests are not counted as references), or -1 for a loop
  // with no safe points. STRESS: the State collects at every safe point, so every loop gets them (the tests run that way).
  bool may_alloc = false, grow_ok = true, stress = false;
  int gc_word = -1;
  // The safe point of a loop edge: where the interpreter's loop_edge is (after an iteration, when the loop goes on). The flags are
  // dead and nothing is pushed there. When the word is set the code leaves through the site's stub, which writes the locals back,
  // and comes back at the entry bound here.
  void safepoint() {
    if (gc_word < 0 || !ok) return;
    if (a.pushes() != 0) {
      fail("internal: values pushed at a loop edge");
      return;
    }
    Code::Site s;
    s.kind = Code::Site::SAFEPOINT;
    for (const auto& kv : reg_of) {
      if (is_tab(kv.second)) continue;  // a table: the frame holds it
      s.bail_slots.push_back(kv.first);
      s.bail_regs.push_back(kv.second);
    }
    s.line = line_stack.empty() ? 0 : line_stack.back();
    int resume = a.label();
    entries.push_back(resume);
    s.entry = static_cast<int>(entries.size());
    sites.push_back(s);
    stubs.push_back(a.label());
    a.cmp_word_imm32(gc_word, 0);
    deopt_jump(CC_NE, static_cast<int>(sites.size()));
    a.bind(resume);
  }
  std::set<int> callee_slots;   // the frame slots used as the function of a call: never a register
  static constexpr int WANT_DISCARD = 2;  // call_expr: the result is not used

  // The source lines (Asm::at_line, for Code::pc_lines): the line of the statement, condition or loop being encoded, innermost last.
  // A node with no line (0) keeps the enclosing one, and leaving a node gives the code after it back to the enclosing line.
  std::vector<int> line_stack;
  struct AtLine {
    Gen& g;
    AtLine(Gen& gen, const Node* n) : g(gen) {
      int line = n && n->line > 0 ? n->line : g.line_stack.empty() ? 0 : g.line_stack.back();
      g.line_stack.push_back(line);
      g.a.at_line(line);
    }
    ~AtLine() {
      g.line_stack.pop_back();
      g.a.at_line(g.line_stack.empty() ? 0 : g.line_stack.back());
    }
    AtLine(const AtLine&) = delete;
    AtLine& operator=(const AtLine&) = delete;
  };

  // The accesses generated so far, by line, for the sites' Site::seen: those of a block are dropped when it ends, so that what is left
  // from a unit's or a statement's start on is what has run when the code leaves it. A line of -1: the path cannot be told (a
  // short-circuited operand, or arms of a conditional expression that differ). BESIDE: a merged count run, which must know them.
  std::vector<Code::LineBytes> log;
  const bool beside = count::merged();
  void push_unit(Unit u) {
    u.log_at = log.size();
    units.push_back(std::move(u));
  }
  void unsure() { log.push_back(Code::LineBytes{-1, 0, 0}); }
  bool seen_from(std::size_t from, std::vector<Code::LineBytes>& out) {
    for (std::size_t i = from; i < log.size(); ++i) {
      if (log[i].line < 0 && beside) return fail("a table access on a path that the counts of a merged run cannot tell");
      if (log[i].line >= 0) out.push_back(log[i]);
    }
    return true;
  }
  static std::map<int, std::pair<std::uint32_t, std::uint32_t>> by_line(const std::vector<Code::LineBytes>& v) {
    std::map<int, std::pair<std::uint32_t, std::uint32_t>> m;
    for (const Code::LineBytes& e : v) {
      m[e.line].first += e.lb;
      m[e.line].second += e.sb;
    }
    return m;
  }

  // An access of the code emitted next (Asm::access), part of the unit being generated. DUP: the interpreter's helper counts it too.
  void access(std::uint32_t lb, std::uint32_t sb, bool dup = false) {
    a.access(lb, sb, dup ? lb : 0);
    if (!dup) log.push_back(Code::LineBytes{a.lines.empty() ? 0 : a.lines.back().line, lb, sb});
    if (!units.empty()) {
      units.back().lb += lb;
      units.back().sb += sb;
    }
  }
  // Ends the innermost unit: what each of its sites leaves uncounted is the rest of the unit's bytes.
  void pop_unit() {
    Unit u = std::move(units.back());
    units.pop_back();
    for (const Unit::Deopt& d : u.deopts) {
      sites[d.site].redo_lb = u.lb - d.lb;
      sites[d.site].redo_sb = u.sb - d.sb;
    }
    if (!units.empty()) {
      units.back().lb += u.lb;
      units.back().sb += u.sb;
    }
  }

  // The two arms of a conditional expression: only one runs, so the unit's bytes after them count the larger, and the sites inside an
  // arm are set so that what they leave uncounted is the rest of their own path.
  struct ArmBytes {
    std::uint32_t lb0 = 0, sb0 = 0, lb1 = 0, sb1 = 0;
    std::size_t s0 = 0, s1 = 0;
    std::size_t log0 = 0;
    std::vector<Code::LineBytes> first;  // the first arm's accesses
  };
  ArmBytes begin_arms() {
    ArmBytes m;
    m.log0 = log.size();
    if (!units.empty()) {
      m.lb0 = units.back().lb;
      m.sb0 = units.back().sb;
      m.s0 = units.back().deopts.size();
    }
    return m;
  }
  void next_arm(ArmBytes& m) {
    m.first.assign(log.begin() + static_cast<std::ptrdiff_t>(m.log0), log.end());
    log.resize(m.log0);
    if (units.empty()) return;
    Unit& u = units.back();
    m.lb1 = u.lb;
    m.sb1 = u.sb;
    m.s1 = u.deopts.size();
    u.lb = m.lb0;
    u.sb = m.sb0;
  }
  void end_arms(const ArmBytes& m) {
    std::vector<Code::LineBytes> second(log.begin() + static_cast<std::ptrdiff_t>(m.log0), log.end());
    if (by_line(m.first) != by_line(second)) {
      log.resize(m.log0);
      unsure();
    }
    if (units.empty()) return;
    Unit& u = units.back();
    std::uint32_t lb = std::max(m.lb1, u.lb), sb = std::max(m.sb1, u.sb);
    for (std::size_t i = m.s0; i < u.deopts.size(); ++i) {
      u.deopts[i].lb += lb - (i < m.s1 ? m.lb1 : u.lb);
      u.deopts[i].sb += sb - (i < m.s1 ? m.sb1 : u.sb);
    }
    u.lb = lb;
    u.sb = sb;
  }

  static Unit make_unit(Node* n, int kind) {
    Unit u;
    u.node = n;
    u.kind = kind;
    return u;
  }

  bool fail(const std::string& m) {
    if (ok) {
      ok = false;
      why = m;
    }
    return false;
  }
  int failt(const std::string& m) {
    fail(m);
    return TY_NONE;
  }

  int new_reg(bool is_float) {
    flt.push_back(is_float ? 1 : 0);
    tab.push_back(0);
    return nregs++;
  }
  // A register of a live-in of the kind of its value in the frame: 0 an integer, 1 a float, 2 a table.
  int new_reg_of_kind(int kind) {
    int r = new_reg(kind == 1);
    tab[static_cast<std::size_t>(r)] = kind == 2 ? 1 : 0;
    return r;
  }
  int entry_kind(int slot) const {
    if (!fr) return 0;
    Tag t = fr->base[slot].t;
    return t == T_TAB ? 2 : t == T_FLT ? 1 : 0;
  }
  bool is_tab(int r) const { return tab[static_cast<std::size_t>(r)] != 0; }

  // The register of a local the loop declares, of type TY (declared just now). The frame slot of a local may be shared with another
  // local of the loop in a block that does not overlap (the parser reuses slots), so a declaration of the other type gets a register of
  // its own, and reg_of then maps the slot to it: a name in the text refers to the latest declaration before it.
  int declare_reg(int slot, int ty) {
    auto it = reg_of.find(slot);
    if (it != reg_of.end() && !is_tab(it->second) && (flt[static_cast<std::size_t>(it->second)] != 0) == (ty == TY_FLT)) return it->second;
    int r = new_reg(ty == TY_FLT);
    reg_of[slot] = r;
    return r;
  }

  // The type of a live-in: the type of its value in the frame when the loop is compiled (an integer for anything but a float).

  // The register of a frame slot the loop uses: a local of the loop (its declaration must have been passed in the text, so that the
  // slot is not one that an outer local shares) or a live-in (loaded at entry, and written back when assigned).
  int slot_reg(int slot, bool write) {
    if (callee_slots.count(slot)) {
      fail("a local used as a function and as a number");
      return -1;
    }
    if (declared.count(slot)) {
      if (!seen.count(slot)) {
        fail("a local of the loop used before its declaration (a slot shared with an outer local)");
        return -1;
      }
      return reg_of[slot];
    }
    auto it = reg_of.find(slot);
    if (it == reg_of.end()) {
      int r = new_reg_of_kind(entry_kind(slot));
      reg_of[slot] = r;
      in_slots.push_back(slot);
      in_regs.push_back(r);
      it = reg_of.find(slot);
    }
    if (write) written.insert(slot);
    return it->second;
  }

  bool is_flt(int r) const { return flt[static_cast<std::size_t>(r)] != 0; }

  // Every slot a local of the loop declares, anywhere in it.
  void collect(Node* n) {
    if (!n) return;
    TierView v;
    jit_view(n, v);
    if (v.kind == TierView::K_DECL || v.kind == TierView::K_FOR)
      for (int s : v.slots) declared.insert(s);
    if (v.kind == TierView::K_BIND) declared.insert(v.slot);  // a hidden slot: a local of the loop, declared where it is bound
    if (v.kind == TierView::K_SETINDEX || v.kind == TierView::K_CALL) may_alloc = true;  // (a math operation too: it does no harm)
    if (v.kind == K_TABLE || v.kind == K_SETFIELD) may_alloc = true;
    for (Node* k : v.kids) collect(k);
    for (Node* k : v.blocks) collect(k);
    collect(v.els);
    collect(v.cond);
  }

  // Leaves the value of the numeric expression N in RAX (the bits of a float) and returns its type. EXPECT is the kind the code expects of
  // a call's result (TY_INT or TY_FLT: the context of the value); other expressions ignore it.
  int expr(Node* n, int expect = TY_NONE) {
    if (!n) return failt("an expression that is missing");
    TierView v;
    jit_view(n, v);
    switch (v.kind) {
      case TierView::K_CONST:
        if (v.k.t == T_INT) {
          a.mov_imm(RAX, v.k.i);
          return TY_INT;
        }
        if (v.k.t == T_FLT) {
          a.mov_imm(RAX, bits_of(v.k.d));
          return TY_FLT;
        }
        return failt("a constant that is not a number");
      case TierView::K_LOCAL: {
        if (v.flag) return failt("a local captured by a closure");
        int r = slot_reg(v.slot, false);
        if (r < 0) return TY_NONE;
        if (is_tab(r)) return failt("a table used as a number");
        a.load(RAX, r);
        return is_flt(r) ? TY_FLT : TY_INT;
      }
      case TierView::K_TEMP: {  // a hidden slot (bound by a K_BIND before it in the text): a local of the loop
        int r = slot_reg(v.slot, false);
        if (r < 0) return TY_NONE;
        if (is_tab(r)) return failt("a table used as a number");
        a.load(RAX, r);
        return is_flt(r) ? TY_FLT : TY_INT;
      }
      case TierView::K_BIND:  // (what follows a link is a field, an index or a call of the value: not a number)
        return failt("a link of a safe navigation chain");
      case TierView::K_COALESCE: {  // `x ?? y`: x unless it is nil
        TierView lv;
        jit_view(v.kids[0], lv);
        // A table element or a vararg can be nil: then the value is y, of the same kind.
        if (lv.kind == TierView::K_INDEX || (lv.kind == TierView::K_VAINDEX && !lv.name)) return index_value(v.kids[0], expect == TY_FLT, v.kids[1]);
        // Anything else the code computes is a number, which is never nil: y is not evaluated. (A call whose result is nil is not
        // the kind the code expects: the interpreter finishes its statement, and evaluates y there.)
        return expr(v.kids[0], expect);
      }
      case TierView::K_VAINDEX:
        if (v.name) {  // `name.n`: the number of extra arguments of the frame
          if (ctx_word < 0) ctx_word = new_reg(false);
          a.load(RDX, ctx_word);
          a.load64_mem(RDX, RDX, 0);
          a.load32_mem(RAX, RDX, kFrameOff.nva);
          return TY_INT;
        }
        return index_value(n, expect == TY_FLT);
      case TierView::K_INDEX:
        return index_value(n, false);
      case TierView::K_FIELD:
        return field_value(n, expect == TY_FLT, false);
      case K_COLD:  // (the value is never used: see cold_site)
        if (!cold_site(n)) return TY_NONE;
        a.mov_imm(RAX, 0);
        return expect == TY_FLT ? TY_FLT : TY_INT;
      case TierView::K_ARITH:
        return arith(v);
      case TierView::K_UNARY: {
        if (v.op == OPX_LEN) return length_of(v.kids[0]);
        if (v.op != AR_BNOT && v.op != AR_UNM) return failt("an operator outside the subset (not)");
        int t = expr(v.kids[0]);
        if (t == TY_NONE) return TY_NONE;
        if (v.op == AR_BNOT) {
          if (t != TY_INT) return failt("a bitwise operator on a float");
          a.not_rax();
          return TY_INT;
        }
        if (t == TY_FLT) a.btc_rax_63();  // the sign bit: -x for every float, NaN included (as the interpreter's -x)
        else a.neg_rax();
        return t;
      }
      case TierView::K_CMP:
      case TierView::K_EQ:
      case TierView::K_AND:
      case TierView::K_OR:
        return failt("a comparison or a logical operator used as a value (only conditions are compiled)");
      case TierView::K_COND: {  // `c ? x : y` (LuaJIT 3.0): two numbers of one kind
        // A deopt in the condition (a table element) goes on at a label inside this expression, which is sound only when nothing of
        // an enclosing expression waits on the machine stack or in an argument area.
        if (a.pushes() > 0 || args_depth > 0) return failt("a conditional expression inside another expression's operands");
        int els = a.label(), end = a.label();
        if (!branch(v.kids[0], false, els)) return TY_NONE;
        ArmBytes arms = begin_arms();
        int t1 = expr(v.kids[1], expect);
        if (t1 == TY_NONE) return TY_NONE;
        a.jmp(end);
        a.bind(els);
        next_arm(arms);
        int t2 = expr(v.kids[2], expect);
        if (t2 == TY_NONE) return TY_NONE;
        end_arms(arms);
        if (t1 != t2) return failt("a conditional expression whose two values are of different kinds (an integer and a float)");
        a.bind(end);
        return t1;
      }
      case TierView::K_CALL:
        if (bound_native(v) || math_op_of(v)) return math_call(v, expect);
        if (expect == TY_NONE) return failt("a call whose result kind is not known here (it is not an operand or a value of a local)");
        return call_expr(n, expect);
      case TierView::K_UPVAL:
      case TierView::K_GLOBAL:
        return failt("an upvalue or a global");
      default:
        return failt("an expression outside the subset");
    }
  }

  // ---- table elements (Table, nfcast.hpp) ----------------------------------------------------------------------------------------------
  // A table element is read or written in the array part only: a key in 1..asize, in a table with no metatable (a store). Every other
  // case is a deopt (a site of the unit, see new_site): the interpreter runs the unit, which does what it does (the hash part, a grow, a
  // metamethod, an error), and the code goes on after it. The element's kind is not a static type: a read is taken as the integer (or
  // float) the operation needs, and an element of another kind is a deopt. So a value read from a table is never assigned to a local
  // (the interpreter's own result could be of another kind than the local, which the code cannot resume past); it is read in a condition
  // (whose truth the interpreter gives back) or stored into a table (whose element takes the tag and payload of the value).

  // The register of the table that the expression N names: a live-in local of the loop (the guard checks it is a table at entry).
  // Or a table the loop reads from another one (`ps[i].x`, `grid[i][j]`): its address goes to a word of its own, which is read back
  // for this one operation. No script code runs and no safe point is passed between the two (a key or a stored value is a number
  // expression without a call), and the table is an element of one the frame holds, so the word is dead before anything collects.
  int table_of(Node* n) {
    TierView v;
    jit_view(n, v);
    if (v.kind == K_COLD) return cold_site(n) ? new_reg_of_kind(2) : -1;  // (a word that is never read)
    if (v.kind == TierView::K_INDEX || v.kind == TierView::K_FIELD) {
      if (!is_tab_expr(n)) return fail_r("an indexed value that is not a table");
      TabInfo ti;
      if (!tab_expr(n, ti)) return -1;
      int w = new_reg_of_kind(2);
      a.store(w, RAX);
      return w;
    }
    if (v.kind != TierView::K_LOCAL || v.flag) return fail_r("an indexed value that is not a table local (a call, an upvalue)");
    int r = slot_reg(v.slot, false);
    if (r < 0) return -1;
    if (!is_tab(r)) return fail_r("an indexed value that is not a table");
    return r;
  }

  // ---- cold code (docs/notes/ast.md, "Cold code") ---------------------------------------------------------------------------------
  // A table access whose node has not settled (K_COLD: in a branch the loop has not taken yet, mostly) is not compiled: the code
  // leaves there for the rest of the iteration (a FINISH site, at the start of the statement: nothing of it has taken effect), the
  // interpreter runs the statement, the node settles and is replaced, and the next takeover makes a version with the access in it
  // (Code::traps, entry_ok). What is generated after the jump never runs; it is generated so that the rest of the loop is.
  std::vector<Node*> traps;
  bool cold_site(Node* n) {
    if (count::enabled()) return fail("a table access that has not settled, in a count run");
    int k = finish_site();  // (a site of its own: it is not counted as a bailout)
    if (!k) return false;
    sites[static_cast<std::size_t>(k - 1)].cold = true;
    traps.push_back(n);
    deopt_jump(-1, k);
    return true;
  }

  // ---- tables as values (docs/notes/ast.md, "Tables made in the loop") ----------------------------------------------------------
  // A table is the value of a constructor, of a table local, or of an element or a field of a table that holds tables. The code
  // has it as an address in RAX for the one operation that takes it: a declaration or an assignment of a table local, which writes
  // it to the local's frame slot at once (frame_store), a store into a table, or a table operation on it. So at a safe point, and
  // at every call that runs script code, each table the code can still use is in a frame slot or inside a table that one holds.
  //
  // What is known of a table when the loop is compiled, for the kinds its elements and fields are read as: a table of the same
  // place in the frame now (SAMPLE: the live-in's value, the first element of the table it is read from, never kept after the
  // compile), or the kind of the items of its constructor (EKIND).
  // A table of a constructor has more: the kind of each positional item (POS) and of each keyed one (FIELDS), and a table built
  // from the same constructor when the loop is compiled (SHAPE), which says at which nodes of the hash part the keys are.
  enum { TY_TAB = 2 };  // (a kind for these guesses only: the item is a table)
  struct TabInfo {
    const Table* sample = nullptr;
    int ekind = TY_NONE;
    std::vector<int> pos;
    std::vector<std::pair<String*, int>> fields;
    const Table* shape = nullptr;
  };
  static int kind_of_value(const Value& e) { return e.t == T_INT ? TY_INT : e.t == T_FLT ? TY_FLT : e.t == T_TAB ? TY_TAB : TY_NONE; }
  // What is known of the table local N when the loop declares it (else null).
  const TabInfo* info_of(Node* n) const {
    TierView v;
    jit_view(n, v);
    if (v.kind != TierView::K_LOCAL || v.flag || !declared.count(v.slot) || !seen.count(v.slot)) return nullptr;
    auto it = reg_of.find(v.slot);
    if (it == reg_of.end()) return nullptr;
    auto ti = tinfo.find(it->second);
    return ti == tinfo.end() ? nullptr : &ti->second;
  }
  // The integer a key node is when it is a constant, else 0.
  static std::int64_t const_key(Node* key) {
    if (!key) return 0;
    TierView kv;
    jit_view(key, kv);
    return kv.kind == TierView::K_CONST && kv.k.t == T_INT ? kv.k.i : 0;
  }
  // The kind the element at KEY of the table T is expected to have: TY_INT, TY_FLT, TY_TAB, or TY_NONE when nothing is known.
  int known_elem(Node* t, Node* key) const {
    std::int64_t k = const_key(key);
    if (const Table* st = sample_of(t)) {
      if (st->asize == 0) return TY_NONE;
      return kind_of_value(st->arr[k >= 1 && k <= static_cast<std::int64_t>(st->asize) ? k - 1 : 0]);
    }
    if (const TabInfo* ti = info_of(t)) {
      if (k >= 1 && k <= static_cast<std::int64_t>(ti->pos.size())) return ti->pos[static_cast<std::size_t>(k - 1)];
      return ti->ekind;
    }
    return TY_NONE;
  }
  int known_field(Node* t, String* name) const {
    if (const Table* st = sample_of(t)) return kind_of_value(st->get_str(name));
    if (const TabInfo* ti = info_of(t))
      for (const auto& f : ti->fields)
        if (f.first == name) return f.second;
    return TY_NONE;
  }
  // A table with the keys of the table T at the same nodes, as far as is known (else null).
  const Table* shape_of(Node* t) const {
    if (const Table* st = sample_of(t)) return st;
    if (const TabInfo* ti = info_of(t)) return ti->shape;
    return nullptr;
  }
  std::map<int, TabInfo> tinfo;  // per register of a table local the loop declares
  int base_word = -1;            // the word that holds the address of the frame's slots (Code::base_reg)
  bool tmp_root = false;         // the loop has a constructor (Code::tmp_root)

  const Table* sample_of(Node* n) const {
    TierView v;
    jit_view(n, v);
    if (v.kind == TierView::K_LOCAL && !v.flag) {
      if (declared.count(v.slot)) {
        auto it = reg_of.find(v.slot);
        if (it == reg_of.end() || !seen.count(v.slot)) return nullptr;
        auto ti = tinfo.find(it->second);
        return ti == tinfo.end() ? nullptr : ti->second.sample;
      }
      if (!fr) return nullptr;
      const Value& t = fr->base[v.slot];
      return t.t == T_TAB ? t.tab() : nullptr;
    }
    if (v.kind == TierView::K_INDEX) {
      const Table* t = sample_of(v.kids[0]);
      if (!t || t->asize == 0) return nullptr;
      std::int64_t k = const_key(v.kids[1]);
      const Value& e = t->arr[k >= 1 && k <= static_cast<std::int64_t>(t->asize) ? k - 1 : 0];
      return e.t == T_TAB ? e.tab() : nullptr;
    }
    if (v.kind == TierView::K_FIELD) {
      const Table* t = sample_of(v.kids[0]);
      if (!t) return nullptr;
      Value f = t->get_str(v.name);
      return f.t == T_TAB ? f.tab() : nullptr;
    }
    return nullptr;
  }
  // Whether N is taken as a table: a constructor, a table local, or an element or a field that the sample says is a table.
  bool is_tab_expr(Node* n) const {
    TierView v;
    jit_view(n, v);
    if (v.kind == K_TABLE) return true;
    if (v.kind == TierView::K_LOCAL && !v.flag) {
      auto it = reg_of.find(v.slot);
      if (declared.count(v.slot)) return it != reg_of.end() && seen.count(v.slot) && is_tab(it->second);
      return it != reg_of.end() ? is_tab(it->second) : entry_kind(v.slot) == 2;
    }
    if (v.kind == TierView::K_INDEX) return known_elem(v.kids[0], v.kids[1]) == TY_TAB;
    if (v.kind == TierView::K_FIELD) return known_field(v.kids[0], v.name) == TY_TAB;
    return false;
  }
  // The slot of N when it is a table local that is a live-in (the tables whose first element chooses a version), else -2.
  int live_in_slot(Node* n) const {
    TierView v;
    jit_view(n, v);
    return v.kind == TierView::K_LOCAL && !v.flag && !declared.count(v.slot) ? v.slot : -2;
  }

  // RAX = the address of the table N gives (is_tab_expr holds), with what is known of it in TI. An element or a field that is not
  // a table at run time is a deopt, like an element of another kind than the code reads (tdeopt).
  bool tab_expr(Node* n, TabInfo& ti) {
    TierView v;
    jit_view(n, v);
    if (v.kind == K_TABLE) return ctor(n, v, ti);
    ti.sample = sample_of(n);
    if (v.kind == TierView::K_LOCAL) {
      int r = slot_reg(v.slot, false);
      if (r < 0) return false;
      if (!is_tab(r)) return fail("a number used as a table");
      auto it = tinfo.find(r);
      if (it != tinfo.end()) ti = it->second;
      a.load(RAX, r);
      return true;
    }
    if (v.kind == TierView::K_INDEX) {
      int tr = table_of(v.kids[0]);
      if (tr < 0) return false;
      int ls = live_in_slot(v.kids[0]);
      if (ls >= 0) note_peek(ls, false, true);
      if (expr(v.kids[1]) != TY_INT) return fail("a table read at a key that is not an integer expression");
      if (!elem_addr(tr)) return false;
      access(sizeof(Value), 0);
    } else if (v.kind == TierView::K_FIELD) {
      int tr = table_of(v.kids[0]);
      if (tr < 0) return false;
      if (!field_addr(tr, v.name, shape_of(v.kids[0]), -1)) return false;
      access(sizeof(Value), 0);
    } else {
      return fail("a value that is not a table");
    }
    a.movzx_eax_mem8(RCX);
    a.cmp_eax_imm8(static_cast<std::uint8_t>(T_TAB));
    if (!tdeopt(CC_NE)) return false;
    a.load64_mem(RAX, RCX, 8);
    return true;
  }
  // A table constructor: the items are computed into a stack area (numbers, the constants nil, false and true, and tables that a
  // frame slot or another table holds; no call and no constructor among them, so nothing is allocated while they wait), then the
  // helper builds the table. RAX = its address. An error of the allocation leaves through the unit's site, where run() raises it.
  bool ctor(Node* n, const TierView& v, TabInfo& ti) {
    if (count::enabled()) return fail("a table constructor, in a count run");
    if (units.empty() || units.back().kind != U_STMT) return fail("a table constructor outside a declaration, an assignment or a store");
    int m = static_cast<int>(v.kids.size());
    if (m > kMaxCtorItems) return fail("a table constructor with more than 16 items");
    if (ctx_word < 0) ctx_word = new_reg(false);
    tmp_root = true;
    if (m > 0) a.reserve(m);
    std::int64_t kinds = 0;
    int ek = TY_NONE;
    bool mixed = false;
    ti = TabInfo();
    // An element read among the items is a deopt that runs the statement in the interpreter (tab_ok): the statement stores a
    // table whatever its items are, and the code after it reads that table from the frame (see decl_table).
    struct Restore {
      bool& ref;
      bool old;
      ~Restore() { ref = old; }
    } restore{tab_ok, tab_ok};
    tab_ok = true;
    ++args_depth;
    for (int k = 0; k < m; ++k) {
      Node* item = v.kids[static_cast<std::size_t>(k)];
      TierView iv;
      jit_view(item, iv);
      int tag;
      if (iv.kind == TierView::K_CONST && (iv.k.t == T_NIL || iv.k.t == T_TRUE || iv.k.t == T_FALSE)) {
        tag = iv.k.t;
        a.mov_imm(RAX, 0);
        mixed = true;
      } else if (iv.kind == K_TABLE) {
        --args_depth;
        return fail("a table constructor among the items of a table constructor");
      } else if (is_tab_expr(item)) {
        TabInfo sub;
        if (!tab_expr(item, sub)) {
          --args_depth;
          return false;
        }
        tag = T_TAB;
        mixed = true;
      } else {
        int t = expr(item);
        if (t == TY_NONE) {
          --args_depth;
          return false;
        }
        tag = t == TY_FLT ? T_FLT : T_INT;
        if (!v.blocks[static_cast<std::size_t>(k)]) {  // a positional item: the kind the elements are read as
          if (ek != TY_NONE && ek != t) mixed = true;
          ek = t;
        }
      }
      int kd = tag == T_INT ? TY_INT : tag == T_FLT ? TY_FLT : tag == T_TAB ? TY_TAB : TY_NONE;
      if (Node* key = v.blocks[static_cast<std::size_t>(k)]) {
        TierView kv;
        jit_view(key, kv);
        ti.fields.emplace_back(kv.k.s(), kd);
      } else {
        ti.pos.push_back(kd);
      }
      kinds |= static_cast<std::int64_t>(tag) << (4 * k);
      a.store_arg(k);
    }
    --args_depth;
    a.load(RDI, ctx_word);
    a.mov_imm(RSI, static_cast<std::int64_t>(reinterpret_cast<std::uintptr_t>(n)));
    a.mov_rr_pub(RDX, RSP);
    a.mov_imm(RCX, m);
    a.mov_imm(R8, kinds);
    call_c(reinterpret_cast<std::uintptr_t>(&jit_table_helper));
    if (m > 0) a.release(m);
    a.test_rax_rax();
    if (!tdeopt(CC_E)) return false;
    ti.ekind = mixed ? TY_NONE : ek;
    if (!ti.fields.empty() && fr) {  // (a table of the compile, which nothing refers to after it)
      Value zeros[kMaxCtorItems];
      for (Value& z : zeros) z = Value::integer(0);
      try {
        ti.shape = jit_table_build(*fr->S, n, zeros);
      } catch (...) {  // (the memory limit: the fields are looked for by the helper)
        ti.shape = nullptr;
      }
    }
    return true;
  }
  // After a declaration or an assignment of a constructor to the table local in word R (frame slot SLOT): the place where the code
  // goes on when the interpreter ran the statement (a deopt among the items). The word is read back from the frame, which has the
  // table either way.
  void rejoin_table(int slot, int r) {
    int l = units.back().cont;
    units.back().cont = a.label();  // (the caller binds this one; no site refers to it)
    a.bind(l);
    a.load(RDX, base_word);
    a.load64_mem(RAX, RDX, 16 * slot + 8);
    a.store(r, RAX);
  }
  // The table in RAX becomes the value of the local in frame slot SLOT: the slot takes it (the tag and the address), so that the
  // collector and the interpreter find it there from now on. RAX is kept.
  void frame_store(int slot) {
    if (base_word < 0) base_word = new_reg(false);
    a.load(RDX, base_word);
    a.store8_imm_mem(RDX, 16 * slot, static_cast<std::uint8_t>(T_TAB));
    a.store64_mem(RDX, 16 * slot + 8, RAX);
  }
  // A table local declared with the value of the table expression E (`local t = {}`, `local p = ps[i]`).
  bool decl_table(int slot, Node* e) {
    struct Restore {
      int& ref;
      int old;
      ~Restore() { ref = old; }
    } restore{finish_k, finish_k};
    TierView ev;
    jit_view(e, ev);
    if (ev.kind != K_TABLE && ev.kind != TierView::K_LOCAL && !finish_k) {  // an element or a field that may not be a table: see index_value
      if (count::enabled()) return fail("a table read into a local, in a count run");
      finish_k = finish_site();
      if (!finish_k) return false;
    }
    TabInfo ti;
    if (!tab_expr(e, ti)) return false;
    auto it = reg_of.find(slot);
    int r = it != reg_of.end() && is_tab(it->second) ? it->second : new_reg_of_kind(2);
    reg_of[slot] = r;
    tinfo[r] = ti;
    frame_store(slot);
    if (ev.kind == K_TABLE) rejoin_table(slot, r);
    else a.store(r, RAX);
    seen.insert(slot);
    return true;
  }
  // `t = e` for a table local T (in word R, frame slot SLOT): a live-in or a local of the loop. The frame slot takes the table
  // too, so the frame is right at every site and at the loop's end without a write-back.
  bool assign_table(int slot, int r, Node* e) {
    if (!is_tab_expr(e)) return fail("an assignment of a value that is not a table to a table local");
    struct Restore {
      int& ref;
      int old;
      ~Restore() { ref = old; }
    } restore{finish_k, finish_k};
    TierView ev;
    jit_view(e, ev);
    if (ev.kind != K_TABLE && ev.kind != TierView::K_LOCAL && !finish_k) {
      if (count::enabled()) return fail("a table read into a local, in a count run");
      finish_k = finish_site();
      if (!finish_k) return false;
    }
    TabInfo ti;
    if (!tab_expr(e, ti)) return false;
    if (tinfo.count(r)) tinfo[r] = ti;
    frame_store(slot);
    if (ev.kind == K_TABLE) rejoin_table(slot, r);
    else a.store(r, RAX);
    return true;
  }

  // ---- fields (docs/notes/ast.md, "Fields") -------------------------------------------------------------------------------------
  // RCX = the address of the value of the field NAME of the table in the word TR, RDX = the table. The field is looked for where
  // the interpreter's node caches it: at the node of the hash part that holds it in SAMPLE (tables built the same way have their
  // keys at the same nodes), checked by the key there; any other table goes through the helper (find_str). A table without the
  // key jumps to ABSENT when there is such a label (RDX is the table there), else it is a deopt.
  bool field_addr(int tr, String* name, const Table* sample, int absent) {
    if (!name->interned) return fail("a field whose name is a long string");
    long ci = sample ? sample->find_str(name) : -1;
    if (ci > (1L << 20)) ci = -1;
    int miss = a.label(), have = a.label();
    a.load(RDX, tr);
    if (ci >= 0) {
      std::int32_t off = static_cast<std::int32_t>(ci) * 32;
      a.cmp32_mem_imm(RDX, kTableOff.hcap, static_cast<std::int32_t>(ci));
      a.jcc(CC_BE, miss);  // unsigned: hcap <= ci
      a.load64_mem(RCX, RDX, kTableOff.nodes);
      a.cmp8_mem_imm(RCX, off, static_cast<std::uint8_t>(T_STR));
      a.jcc(CC_NE, miss);
      a.mov_imm(R10, static_cast<std::int64_t>(reinterpret_cast<std::uintptr_t>(name)));
      a.cmp_r64_mem(R10, RCX, off + 8);
      a.jcc(CC_NE, miss);
      a.add_r_imm32(RCX, off + 16);
      a.jmp(have);
    }
    a.bind(miss);
    a.mov_rr_pub(RDI, RDX);
    a.mov_imm(RSI, static_cast<std::int64_t>(reinterpret_cast<std::uintptr_t>(name)));
    call_c(reinterpret_cast<std::uintptr_t>(&jit_field_addr));
    a.mov_rr_pub(RCX, RAX);
    a.load(RDX, tr);
    a.test_rr(RCX);
    if (absent >= 0) a.jcc(CC_E, absent);
    else if (!tdeopt(CC_E)) return false;
    a.bind(have);
    return true;
  }
  // A field read as a number, into RAX (as index_value: the kind is the field's in the sample, else FLT; FLEX takes either).
  int field_value(Node* n, bool flt, bool flex) {
    struct Restore {
      int& ref;
      int old;
      ~Restore() { ref = old; }
    } restore{finish_k, finish_k};
    if (count::enabled()) return failt("a field, in a count run");
    if (!tab_ok && !finish_k) {
      finish_k = finish_site();
      if (!finish_k) return TY_NONE;
    }
    TierView v;
    jit_view(n, v);
    int kf = known_field(v.kids[0], v.name);
    if (!flex && (kf == TY_INT || kf == TY_FLT)) flt = kf == TY_FLT;
    const Table* s = shape_of(v.kids[0]);
    int tr = table_of(v.kids[0]);
    if (tr < 0) return TY_NONE;
    if (!field_addr(tr, v.name, s, -1)) return TY_NONE;
    access(sizeof(Value), 0);
    a.movzx_eax_mem8(RCX);
    return number_at_rcx(flt, flex);
  }
  // The number whose Value is at RCX, its tag in EAX, into RAX: an integer, or a float when FLT; with FLEX either, as a float. Any
  // other tag is a deopt.
  int number_at_rcx(bool flt, bool flex) {
    if (flex) {  // a float as it is, an integer converted
      int isf = a.label(), end = a.label();
      a.cmp_eax_imm8(static_cast<std::uint8_t>(T_FLT));
      a.jcc(CC_E, isf);
      a.cmp_eax_imm8(static_cast<std::uint8_t>(T_INT));
      if (!tdeopt(CC_NE)) return TY_NONE;
      a.load64_mem(RAX, RCX, 8);
      a.cvtsi2sd(0, RAX);
      a.movq_r_x(RAX, 0);
      a.jmp(end);
      a.bind(isf);
      a.load64_mem(RAX, RCX, 8);
      a.bind(end);
      return TY_FLT;
    }
    a.cmp_eax_imm8(static_cast<std::uint8_t>(flt ? T_FLT : T_INT));
    if (!tdeopt(CC_NE)) return TY_NONE;
    a.load64_mem(RAX, RCX, 8);
    return flt ? TY_FLT : TY_INT;
  }
  // The value V of a store, for a table element or a field: its tag is known when the loop is compiled (a number, a nil or a
  // boolean constant, a table). RAX = its payload; the tag is returned, or -1.
  int stored_value(Node* n) {
    TierView vv;
    jit_view(n, vv);
    if (vv.kind == TierView::K_CONST && (vv.k.t == T_NIL || vv.k.t == T_TRUE || vv.k.t == T_FALSE)) {
      a.mov_imm(RAX, 0);
      return vv.k.t;
    }
    if (is_tab_expr(n)) {
      TabInfo ti;
      return tab_expr(n, ti) ? T_TAB : -1;
    }
    int tv = expr(n);
    if (tv == TY_NONE) return -1;
    return tv == TY_FLT ? T_FLT : T_INT;
  }
  // `t.name = v`, the interpreter's store to a field of a table (SetFieldTab): a field that is there and not nil is written in
  // place, whatever the metatable (no metamethod can intervene), and the cache of absent metamethods is cleared. Any other store
  // to a table without a metatable is the interpreter's own (set_str, through the helper); with one it is a deopt.
  bool setfield(const TierView& v) {
    if (count::enabled()) return fail("a field, in a count run");
    int td = table_of(v.kids[0]);
    if (td < 0) return false;
    int tag = stored_value(v.kids[1]);
    if (tag < 0) return false;
    a.push_rax();
    int slow = a.label(), done = a.label();
    if (!field_addr(td, v.name, shape_of(v.kids[0]), slow)) return false;
    a.cmp8_mem_imm(RCX, 0, 0);
    a.jcc(CC_E, slow);
    a.load_rsp(RAX, 0);
    access(0, sizeof(Value));
    a.store8_imm_mem(RCX, 0, static_cast<std::uint8_t>(tag));
    a.store64_mem(RCX, 8, RAX);
    a.store8_imm_mem(RDX, kTableOff.absent, 0);
    a.jmp(done);
    a.bind(slow);
    a.cmp64_mem_imm0(RDX, kTableOff.meta);
    if (!tdeopt(CC_NE)) return false;  // a metatable: __newindex may apply
    if (ctx_word < 0) ctx_word = new_reg(false);
    a.load_rsp(R8, 0);
    a.mov_rr_pub(RSI, RDX);
    a.mov_imm(RDX, static_cast<std::int64_t>(reinterpret_cast<std::uintptr_t>(v.name)));
    a.mov_imm(RCX, tag);
    a.load(RDI, ctx_word);
    call_c(reinterpret_cast<std::uintptr_t>(&jit_setfield_helper));
    a.test_rax_rax();
    if (!tdeopt(CC_NE)) return false;
    a.bind(done);
    a.release(1);
    return true;
  }
  int fail_r(const std::string& m) {
    fail(m);
    return -1;
  }
  // A deopt at a table operation (see new_site): true when the site is made. While an element is read into a local (FINISH_K, see
  // index_value) the deopt is that read's FINISH site: the interpreter runs the statement, and the rest of the iteration.
  std::vector<Code::Peek> peeks;  // the kind each table's elements are read into locals as (Code::peeks)
  void note_peek(int slot, bool f, bool t = false) {
    for (const Code::Peek& p : peeks)
      if (p.slot == slot && p.flt == f && p.tab == t) return;
    peeks.push_back(Code::Peek{slot, f, t});
  }
  int finish_k = 0;
  bool tdeopt(int cc) {
    if (finish_k) {
      deopt_jump(cc, finish_k);
      return true;
    }
    int k = new_site(true);
    if (!k) return false;
    deopt_jump(cc, k);
    return true;
  }
  // RCX = the address of the element at the key in RAX (an integer) of the table in the register TR, when the key is in 1..asize (RDX holds
  // the table, R10 the key less one). Any other key is a deopt. Reads the table's fields each time: the array can move when it grows.
  bool elem_addr(int tr) {
    a.mov_rr_pub(R10, RAX);
    a.sub_r_imm8(R10, 1);
    a.load(RDX, tr);
    a.load32_mem(RCX, RDX, kTableOff.asize);
    a.cmp_rr(R10, RCX);
    if (!tdeopt(CC_AE)) return false;  // unsigned: key-1 >= asize (the key is outside the array part)
    a.load64_mem(RCX, RDX, kTableOff.arr);
    a.shl_r_imm8(R10, 4);
    a.add_rr(RCX, R10);
    return true;
  }
  // RCX = the address of the vararg at the key in RAX (an integer) of the frame's named vararg (K_VAINDEX: the frame's extra
  // arguments, 16-byte Values at Frame::va, Frame::nva of them; the frame is the first word of the run's context). A key outside
  // 1..nva jumps to ABSENT when there is such a label (the value is nil there: no metatable can answer), else it is a deopt.
  bool vararg_addr(int absent) {
    if (ctx_word < 0) ctx_word = new_reg(false);
    a.mov_rr_pub(R10, RAX);
    a.sub_r_imm8(R10, 1);
    a.load(RDX, ctx_word);
    a.load64_mem(RDX, RDX, 0);
    a.load32_mem(RCX, RDX, kFrameOff.nva);
    a.cmp_rr(R10, RCX);
    if (absent >= 0) a.jcc(CC_AE, absent);
    else if (!tdeopt(CC_AE)) return false;  // unsigned: key-1 >= nva
    a.load64_mem(RCX, RDX, kFrameOff.va);
    a.shl_r_imm8(R10, 4);
    a.add_rr(RCX, R10);
    return true;
  }
  // A table element (K_INDEX) or a vararg (K_VAINDEX with a key) read as a number, into RAX: an integer, or a float when FLT. Any
  // other element is a deopt. DFLT (`elem ?? dflt`): a nil element gives the value of DFLT instead, which must be of the same kind;
  // for a table only when it has no metatable (an __index could answer a nil), else that is a deopt too.
  // The kind is the kind of the table's first element (of the first vararg) in the frame the loop is compiled in, when that is a
  // number: arrays are mostly of one kind, and an integer read beside a float operand is converted like any integer. Else it is FLT,
  // the caller's guess from the other operand. With DFLT it is the kind of DFLT.
  // In a condition or a table store (tab_ok) a deopt runs that unit in the interpreter and the code goes on. Anywhere else the value
  // goes to a local, whose kind the interpreter's value might not have: the deopt is a FINISH site (see finish_site), which leaves
  // the code for the rest of the iteration.
  int peek_kind(const TierView& v) const {
    if (!fr) return TY_NONE;
    const Value* e = nullptr;
    if (v.kind == TierView::K_VAINDEX) {
      if (fr->nva > 0) e = &fr->va[0];
    } else {
      int k = known_elem(v.kids[0], v.kids[1]);
      return k == TY_TAB ? TY_NONE : k;
    }
    return !e ? TY_NONE : e->t == T_INT ? TY_INT : e->t == T_FLT ? TY_FLT : TY_NONE;
  }
  // FLEX: the value is an operand of float arithmetic whose other operand is a float (the caller knows), so an integer element is as
  // good as a float one: it is converted, as the interpreter converts the integer operand of such an operation. The result is a float.
  int index_value(Node* n, bool flt, Node* dflt = nullptr, bool flex = false) {
    struct Restore {
      int& ref;
      int old;
      ~Restore() { ref = old; }
    } restore{finish_k, finish_k};
    if (!tab_ok && !finish_k) {
      // (the interpreter runs the statement again and counts its reads again; the ones the code made before it left are not set
      // against that here, so a count run keeps to the units whose bytes are accounted for)
      if (count::enabled()) return failt("a table element read into a local, in a count run");
      finish_k = finish_site();
      if (!finish_k) return TY_NONE;
    }
    return index_value_(n, flt, dflt, flex && !dflt);
  }
  int index_value_(Node* n, bool flt, Node* dflt, bool flex) {
    TierView v;
    jit_view(n, v);
    const bool va = v.kind == TierView::K_VAINDEX;
    int pk = peek_kind(v);
    if (dflt) {
      if (leaf(dflt)) flt = is_float_leaf(dflt);
      if (pk != TY_NONE && (pk == TY_FLT) != flt) return failt("a '??' whose two values are of different kinds (an integer and a float)");
    } else if (pk != TY_NONE && !flex) {
      flt = pk == TY_FLT;
    }
    int tr = -1;
    if (!va) {
      tr = table_of(v.kids[0]);
      if (tr < 0) return TY_NONE;
    }
    if (!dflt && !flex) {  // the kind this read takes: what chooses between the versions of the loop's code (peeks_ok)
      if (va) {
        note_peek(-1, flt);
      } else {
        int ls = live_in_slot(v.kids[0]);
        if (ls >= 0) note_peek(ls, flt);
      }
    }
    if (expr(v.kids[va ? 0 : 1]) != TY_INT) return failt("a table read at a key that is not an integer expression");
    int nil_l = dflt ? a.label() : -1, have = dflt ? a.label() : -1, end = dflt ? a.label() : -1;
    if (va ? !vararg_addr(nil_l) : !elem_addr(tr)) return TY_NONE;
    if (!va) access(sizeof(Value), 0);  // (the interpreter's read of a vararg counts no bytes)
    a.movzx_eax_mem8(RCX);
    if (!flex) a.cmp_eax_imm8(static_cast<std::uint8_t>(flt ? T_FLT : T_INT));
    if (dflt) {
      a.jcc(CC_E, have);
      a.test_eax_eax();
      if (!tdeopt(CC_NE)) return TY_NONE;  // neither the kind nor nil
      if (!va) {
        a.cmp64_mem_imm0(RDX, kTableOff.meta);  // (RDX still holds the table)
        if (!tdeopt(CC_NE)) return TY_NONE;
      }
      a.bind(nil_l);
      std::size_t at = log.size();
      int td = expr(dflt, flt ? TY_FLT : TY_INT);
      if (td == TY_NONE) return TY_NONE;
      if (td != (flt ? TY_FLT : TY_INT)) return failt("a '??' whose two values are of different kinds (an integer and a float)");
      if (log.size() > at) unsure();  // the default may not run
      a.jmp(end);
      a.bind(have);
      a.load64_mem(RAX, RCX, 8);
      a.bind(end);
      return flt ? TY_FLT : TY_INT;
    }
    if (flex) return number_at_rcx(flt, true);
    if (!tdeopt(CC_NE)) return TY_NONE;
    a.load64_mem(RAX, RCX, 8);
    return flt ? TY_FLT : TY_INT;
  }
  // The value of N as a number of the kind a table element is read as: a table read takes the float kind when its other operand is a
  // float, and with FLEX (float arithmetic) an integer element is converted there.
  int expr_hint(Node* n, bool flt, bool flex = false) {
    TierView v;
    jit_view(n, v);
    if (v.kind == TierView::K_INDEX || (v.kind == TierView::K_VAINDEX && !v.name)) return index_value(n, flt, nullptr, flex && flt);
    if (v.kind == TierView::K_FIELD) return field_value(n, flt, flex && flt);
    if (v.kind == TierView::K_COALESCE) {
      TierView lv;
      jit_view(v.kids[0], lv);
      if (lv.kind == TierView::K_INDEX || (lv.kind == TierView::K_VAINDEX && !lv.name)) return index_value(v.kids[0], flt, v.kids[1]);
    }
    return expr(n);
  }
  // `#t` for a live-in table without a metatable, into RAX: the interpreter's Table::length. That is asize unless the array part ends
  // in a nil, where the helper finds the border. A metatable (a __len may answer) is a deopt, of the same kind as a table read's: the
  // unit's own in a condition or a table store, else a FINISH site (the value goes to a local, and a __len gives any kind).
  int length_of(Node* n) {
    struct Restore {
      int& ref;
      int old;
      ~Restore() { ref = old; }
    } restore{finish_k, finish_k};
    if (!tab_ok && !finish_k) {
      if (count::enabled()) return failt("a table's length read into a local, in a count run");
      finish_k = finish_site();
      if (!finish_k) return TY_NONE;
    }
    int tr = table_of(n);
    if (tr < 0) return TY_NONE;
    int done = a.label();
    a.load(RDX, tr);
    a.cmp64_mem_imm0(RDX, kTableOff.meta);
    if (!tdeopt(CC_NE)) return TY_NONE;
    a.load32_mem(RAX, RDX, kTableOff.asize);  // (zero-extended)
    a.test_eax_eax();
    a.jcc(CC_E, done);
    a.load64_mem(RCX, RDX, kTableOff.arr);
    a.mov_rr_pub(R10, RAX);
    a.shl_r_imm8(R10, 4);
    a.add_rr(RCX, R10);
    a.movzx_r32_mem8(R10, RCX, -static_cast<std::int32_t>(sizeof(Value)));  // the tag of arr[asize - 1]
    a.test_r32(R10);
    a.jcc(CC_NE, done);
    a.mov_rr_pub(RDI, RDX);
    call_c(reinterpret_cast<std::uintptr_t>(&jit_tab_len));
    a.bind(done);
    return TY_INT;
  }
  // A constant float, or a local of the loop or a live-in that holds a float (the kind a table read beside it is taken as).
  bool is_float_leaf(Node* n) {
    TierView v;
    jit_view(n, v);
    if (v.kind == TierView::K_CONST) return v.k.t == T_FLT;
    if (v.kind != TierView::K_LOCAL || v.flag) return false;
    auto it = reg_of.find(v.slot);
    if (it != reg_of.end()) return is_flt(it->second);
    return !declared.count(v.slot) && entry_kind(v.slot) == 1;
  }
  // `t[k] = v`, the interpreter's store into a table at an integer key (SetIndexArr). The key, then the value: an integer or a float, a nil or
  // a boolean constant, or a copy of another table's element (a nil there is a deopt). The store needs the table to have no metatable and
  // the key in 1..asize; the element takes the value's tag and payload, and the table's cache of absent metamethods is cleared, as the
  // interpreter's set_int clears it. A store that grows the table, or into the hash part, is a deopt.
  bool setindex(const TierView& v) {
    int td = table_of(v.kids[0]);
    if (td < 0) return false;
    if (expr(v.kids[1]) != TY_INT) return fail("a store at a key that is not an integer expression");
    a.push_rax();
    TierView vv;
    jit_view(v.kids[2], vv);
    if (vv.kind == TierView::K_INDEX) {
      int ts = table_of(vv.kids[0]);
      if (ts < 0) return false;
      if (expr(vv.kids[1]) != TY_INT) return fail("a table read at a key that is not an integer expression");
      if (!elem_addr(ts)) return false;
      a.movzx_eax_mem8(RCX);
      a.test_eax_eax();
      if (!tdeopt(CC_E)) return false;  // a nil: a hole, or a lookup that a metatable could answer
      access(sizeof(Value), 0);
      a.mov_rr_pub(R8, RAX);
      a.load64_mem(R9, RCX, 8);
    } else if (vv.kind == TierView::K_CONST && (vv.k.t == T_NIL || vv.k.t == T_TRUE || vv.k.t == T_FALSE)) {
      a.mov_imm(R8, vv.k.t == T_NIL ? 0 : vv.k.t == T_TRUE ? 2 : 1);  // the tags: nil 0, false 1, true 2
      a.mov_imm(R9, 0);
    } else if (is_tab_expr(v.kids[2])) {  // a table: a constructor's (in the root until it is stored), or a table local's
      TabInfo ti;
      if (!tab_expr(v.kids[2], ti)) return false;
      a.mov_rr_pub(R9, RAX);
      a.mov_imm(R8, T_TAB);
    } else {
      int tv = expr(v.kids[2]);
      if (tv == TY_NONE) return false;
      a.mov_rr_pub(R9, RAX);
      a.mov_imm(R8, tv == TY_FLT ? T_FLT : T_INT);
    }
    a.pop_rax();  // the key
    a.load(RDX, td);
    a.cmp64_mem_imm0(RDX, kTableOff.meta);
    if (!tdeopt(CC_NE)) return false;  // a metatable: __newindex may apply
    a.mov_rr_pub(R10, RAX);
    a.sub_r_imm8(R10, 1);
    a.load32_mem(RCX, RDX, kTableOff.asize);
    a.cmp_rr(R10, RCX);
    int fast = -1, done = -1;
    if (!grow_ok) {
      if (!tdeopt(CC_AE)) return false;  // outside 1..asize: the hash part, or a grow
    } else {
      // Outside 1..asize (unsigned: key-1 >= asize): the interpreter's own store, through the helper (an append, a grow, the hash
      // part). It may allocate; nothing is live in a caller-saved register after it (the statement ends here), and the collector
      // is not run by it (see gc_mark). An error of the allocation leaves through the unit's site, where run() raises it.
      // An append with room (the key is asize + 1, asize < acap, nothing waits in the hash part, and the value is not nil) is
      // set_int's own steps in place: the element is written at arr[asize] and asize is one more. Nothing is allocated.
      fast = a.label();
      done = a.label();
      int call = a.label();
      a.jcc(CC_B, fast);
      a.jcc(CC_NE, call);                         // not asize + 1
      a.cmp_r32_mem(RCX, RDX, kTableOff.acap);
      a.jcc(CC_AE, call);                         // the array part is full: it grows
      a.cmp32_mem_imm0(RDX, kTableOff.hused);
      a.jcc(CC_NE, call);                         // keys of the hash part may move over (absorb)
      a.test_r32(R8);
      a.jcc(CC_E, call);                          // a nil: no store
      a.inc32_mem(RDX, kTableOff.asize);
      a.jmp(fast);
      a.bind(call);
      if (ctx_word < 0) ctx_word = new_reg(false);
      a.mov_rr_pub(RSI, RDX);  // the table
      a.mov_rr_pub(RDX, RAX);  // the key
      a.mov_rr_pub(RCX, R8);   // the tag
      a.mov_rr_pub(R8, R9);    // the payload
      a.load(RDI, ctx_word);
      call_c(reinterpret_cast<std::uintptr_t>(&jit_store_helper));
      a.test_rax_rax();
      if (!tdeopt(CC_NE)) return false;
      a.jmp(done);
      a.bind(fast);
    }
    a.load64_mem(RCX, RDX, kTableOff.arr);
    a.shl_r_imm8(R10, 4);
    a.add_rr(RCX, R10);
    access(0, sizeof(Value));
    a.store8_mem(RCX, 0, R8);
    a.store64_mem(RCX, 8, R9);
    a.store8_imm_mem(RDX, kTableOff.absent, 0);
    if (done >= 0) a.bind(done);
    return true;
  }

  // An arithmetic operation. The operands are numbers (integers or floats); an integer operand of a float operation is converted to
  // a double first, as the interpreter does (arith_numbers). `/` and `^` always give a float.
  int arith(const TierView& v) {
    switch (v.op) {
      case AR_ADD: case AR_SUB: case AR_MUL: case AR_DIV: case AR_POW: case AR_IDIV: case AR_MOD:
      case AR_BAND: case AR_BOR: case AR_BXOR: case AR_SHL: case AR_SHR: case AR_SAR:
        break;
      default:
        return failt("an operator outside the subset");
    }
    int tl = TY_NONE, tr = TY_NONE;
    bool bits = v.op == AR_BAND || v.op == AR_BOR || v.op == AR_BXOR || v.op == AR_SHL || v.op == AR_SHR || v.op == AR_SAR;
    if (!binary(v.kids[0], v.kids[1], tl, tr, !bits)) return TY_NONE;
    bool ints = tl == TY_INT && tr == TY_INT;
    switch (v.op) {
      case AR_DIV:  // x / y: a float division (a zero divisor gives inf, -inf or nan, no error)
        to_xmm(tl, tr);
        a.sd_op(a.in.divsd, 0, 1);
        a.movq_r_x(RAX, 0);
        return TY_FLT;
      case AR_POW:  // x ^ y: the call of pow (the interpreter's flt_pow)
        to_xmm(tl, tr);
        call_dbl2(reinterpret_cast<std::uintptr_t>(&jit_pow));
        return TY_FLT;
      case AR_ADD: case AR_SUB: case AR_MUL:
        if (!ints) {
          to_xmm(tl, tr);
          a.sd_op(v.op == AR_ADD ? a.in.addsd : v.op == AR_SUB ? a.in.subsd : a.in.mulsd, 0, 1);
          a.movq_r_x(RAX, 0);
          return TY_FLT;
        }
        if (v.op == AR_ADD) a.add_rax_rcx();
        else if (v.op == AR_SUB) a.sub_rax_rcx();
        else a.imul_rax_rcx();
        return TY_INT;
      case AR_IDIV: case AR_MOD:
        if (!ints) {  // a float floor division or modulo: the interpreter's functions (no error for a zero divisor)
          to_xmm(tl, tr);
          call_dbl2(reinterpret_cast<std::uintptr_t>(v.op == AR_MOD ? &jit_fmod : &jit_fidiv));
          return TY_FLT;
        }
        floordiv(v.op == AR_MOD);
        return TY_INT;
      default:  // the bitwise operators: integers only (a float with an integer value is refused as well)
        if (!ints) return failt("a bitwise operator on a float");
        if (v.op == AR_BAND) a.and_rax_rcx();
        else if (v.op == AR_BOR) a.or_rax_rcx();
        else if (v.op == AR_BXOR) a.xor_rax_rcx();
        else if (v.op == AR_SAR) a.sar_rax_rcx();
        else a.shift_rax_rcx(v.op == AR_SHR);
        return TY_INT;
    }
  }

  // The math library functions the code runs as operations (MathOp, nfcast_impl.hpp): the callee is a constant native (a field bound at
  // load, State::bind_globals), or a local, an upvalue or a global that holds the function when the loop is compiled (entry_ok checks
  // the binding at every takeover: Code::math_guards). The results are the interpreter's (nfcast_lib.cpp's m_floor and the others).
  static bool bound_native(const TierView& v) {
    TierView fv;
    jit_view(v.kids[0], fv);
    return fv.kind == TierView::K_CONST && fv.k.is_native();
  }
  // The value a callee names now: a constant, or what its binding holds in the frame the loop is compiled in.
  bool callee_value(const TierView& fv, Value& out) const {
    switch (fv.kind) {
      case TierView::K_CONST: out = fv.k; return true;
      case TierView::K_LOCAL: {
        if (!fr || fv.slot < 0) return false;
        const Value& sv = fr->base[fv.slot];
        if (fv.flag && sv.t != T_CELL) return false;
        out = fv.flag ? static_cast<Cell*>(sv.o)->v : sv;
        return true;
      }
      case TierView::K_UPVAL:
        if (!fr || fv.index < 0 || static_cast<std::uint32_t>(fv.index) >= fr->cl->nup || !fr->cl->up[fv.index]) return false;
        out = fr->cl->up[fv.index]->v;
        return true;
      case TierView::K_GLOBAL:
        if (!fr) return false;
        out = fr->S->globals->get_str(fv.name);
        return true;
      case TierView::K_FIELD: {  // `math.floor`: a field of the table a global holds (a field that is there is read raw)
        TierView ov;
        jit_view(fv.kids[0], ov);
        if (!fr || ov.kind != TierView::K_GLOBAL) return false;
        Value g = fr->S->globals->get_str(ov.name);
        if (g.t != T_TAB) return false;
        out = g.tab()->get_str(fv.name);
        return true;
      }
      default: return false;
    }
  }
  // The MathOp of the call V, or 0: a query (math_call records the guard).
  int math_op_of(const TierView& v) const {
    if (v.kind != TierView::K_CALL) return 0;
    TierView fv;
    jit_view(v.kids[0], fv);
    Value cv;
    if (!callee_value(fv, cv)) return 0;
    if (fv.kind == TierView::K_LOCAL && (declared.count(fv.slot) || written.count(fv.slot) || reg_of.count(fv.slot))) return 0;
    // In a count run a function read from a global or a field stays a call (through the helper, or refused, as it was): the
    // interpreter counts the read of the global and of the field on the line of that node, which is not the code's to give.
    if ((fv.kind == TierView::K_GLOBAL || fv.kind == TierView::K_FIELD) && count::enabled()) return 0;
    return native_math_op(cv);
  }
  std::vector<Code::MathGuard> math_guards;
  bool native_ops = false;
  // A call that gives exactly one value: a math function the code runs as an operation.
  bool one_value(Node* n) const {
    TierView v;
    jit_view(n, v);
    return math_op_of(v) != 0;
  }
  // A site the code leaves for good when an operation's result is not of the kind the code has it as (Code::Site, FINISH): the
  // interpreter runs the statement the operation is in from its start, and the rest of the iteration. That is the statement again, so
  // nothing of it may have taken effect: no call of it has been made yet (its stores come after its operands). The number of the site,
  // or 0 with the failure recorded.
  int finish_site() {
    if (levels.empty()) return fail("an operation that the interpreter may have to redo, in the condition of the loop"), 0;
    if (inner_loops > 0) return fail("an operation that the interpreter may have to redo, in a loop inside the loop"), 0;
    if (levels.back().done_calls > 0) return fail("an operation that the interpreter may have to redo, after a call in the same statement"), 0;
    Code::Site site;
    site.kind = Code::Site::FINISH;
    for (int lv = static_cast<int>(levels.size()) - 1; lv >= 0; --lv) {
      const Level& K = levels[static_cast<std::size_t>(lv)];
      std::size_t from = lv == static_cast<int>(levels.size()) - 1 ? K.idx : K.idx + 1;  // the statement itself, then the ones after it
      for (std::size_t j = from; j < K.kids->size(); ++j) site.chain.push_back((*K.kids)[j]);
    }
    for (const auto& kv : reg_of) {
      if (is_tab(kv.second)) continue;  // a table: the frame holds it
      site.bail_slots.push_back(kv.first);
      site.bail_regs.push_back(kv.second);
    }
    site.line = line_stack.empty() ? 0 : line_stack.back();
    if (!seen_from(levels.back().log_at, site.seen)) return 0;
    sites.push_back(site);
    stubs.push_back(a.label());
    return static_cast<int>(sites.size());
  }
  // RAX (an integer or a float, T) as a double in XMM register X.
  void rax_to_xmm(int x, int t) {
    if (t == TY_INT) a.cvtsi2sd(x, RAX);
    else a.movq_x_r(x, RAX);
  }
  int math_call(const TierView& v, int expect) {
    TierView fv;
    jit_view(v.kids[0], fv);
    int op = math_op_of(v);
    if (!op) return failt("a call of a library function the code does not lower");
    std::size_t n = v.kids.size() - 1;
    // The number of arguments: the function's own, and a last argument that may be several values (a call) only where the function
    // does not look past it.
    bool ok, fixed = true;
    switch (op) {
      case MO_MIN: case MO_MAX: ok = n >= 1 && n <= 8; fixed = false; break;
      case MO_FMOD: ok = n == 2; break;
      case MO_ATAN: ok = n == 1 || n == 2; fixed = n == 2; break;
      case MO_LOG: ok = n == 1; fixed = false; break;
      case MO_ULT: return failt("math.ult (the code has no boolean values)");
      default: ok = n == 1; break;
    }
    if (!ok) return failt(std::string("math.") + math_op_name(op) + " called with a number of arguments the code does not lower");
    if (v.multi_last && !fixed && !one_value(v.kids[n])) return failt("a math function whose last argument may be several values");
    if (fv.kind != TierView::K_CONST) {  // through a binding: the guard
      if (fv.kind == TierView::K_LOCAL) {
        if (declared.count(fv.slot) || written.count(fv.slot) || reg_of.count(fv.slot))
          return failt("a local used as a function that the loop also computes with or assigns");
        callee_slots.insert(fv.slot);
      }
      Code::MathGuard g;
      g.kind = fv.kind == TierView::K_UPVAL ? 0 : fv.kind == TierView::K_GLOBAL ? 1 : fv.kind == TierView::K_FIELD ? 3 : 2;
      g.idx = fv.kind == TierView::K_UPVAL ? fv.index : fv.slot;
      g.cell = fv.flag;
      g.name = fv.name;
      g.op = op;
      if (fv.kind == TierView::K_FIELD) {
        TierView ov;
        jit_view(fv.kids[0], ov);
        g.field = fv.name;
        g.name = ov.name;
      }
      math_guards.push_back(g);
    }
    native_ops = true;
    // The kind a call among the arguments is expected to give: the context's, else a float for the functions of floats.
    int want = expect != TY_NONE ? expect : (op == MO_ABS || op == MO_MIN || op == MO_MAX || op == MO_TOINTEGER) ? TY_INT : TY_FLT;
    if (op == MO_SQRT && expect == TY_NONE) want = TY_INT;  // (as it was)
    if (op == MO_MIN || op == MO_MAX) {
      for (std::size_t i = 1; i <= n; ++i)  // the arguments are of one kind: a leaf among them says which a call gives
        if (leaf(v.kids[i])) want = is_float_leaf(v.kids[i]) ? TY_FLT : TY_INT;
      int t = expr(v.kids[1], want);
      if (t == TY_NONE) return TY_NONE;
      for (std::size_t i = 2; i <= n; ++i) {  // best = the first; each next one replaces it when it is less (greater), as m_min does
        a.push_rax();
        int ti = expr(v.kids[i], t);
        if (ti == TY_NONE) return TY_NONE;
        if (ti != t) return failt("math.min or math.max of an integer and a float (the result's kind depends on the values)");
        a.mov_rcx_rax();
        a.pop_rax();
        if (t == TY_INT) {
          a.cmp_rax_rcx();
          if (op == MO_MIN) a.cmovg_rax_rcx();  // v < best
          else a.cmovl_rax_rcx();               // best < v
        } else {
          // minsd b, a is `b < a ? b : a`, maxsd b, a is `b > a ? b : a`: the second operand when the two are not ordered (a nan, two
          // zeros), which is the interpreter's `v < best ? v : best` and `best < v ? v : best` with b = v and a = best.
          to_xmm(TY_FLT, TY_FLT);
          a.sd_op(op == MO_MIN ? a.in.minsd : a.in.maxsd, 1, 0);
          a.movq_r_x(RAX, 1);
        }
      }
      return t;
    }
    if (op == MO_FMOD || (op == MO_ATAN && n == 2)) {
      int tl = TY_NONE, tr = TY_NONE;
      if (!binary(v.kids[1], v.kids[2], tl, tr)) return TY_NONE;
      if (op == MO_FMOD && tl == TY_INT && tr == TY_INT) {
        // m_fmod on integers: a zero divisor is an error (the interpreter raises it), -1 gives 0, else C's remainder
        zero_check();
        if (!ok) return TY_NONE;
        int norm = a.label(), done = a.label();
        a.cmp_rcx_m1();
        a.jcc(CC_NE, norm);
        a.xor_eax_eax();
        a.jmp(done);
        a.bind(norm);
        a.cqo();
        a.idiv_rcx();
        a.mov_rax_rdx();
        a.bind(done);
        return TY_INT;
      }
      to_xmm(tl, tr);
      call_dbl2(reinterpret_cast<std::uintptr_t>(op == MO_FMOD ? &jit_cfmod : &jit_atan2));
      return TY_FLT;
    }
    int t = expr(v.kids[1], want);
    if (t == TY_NONE) return TY_NONE;
    if (t != TY_INT && t != TY_FLT) return failt("a math function of something that is not a number");
    switch (op) {
      case MO_SQRT:
        rax_to_xmm(0, t);
        a.sd_op(a.in.sqrtsd, 0, 0);
        a.movq_r_x(RAX, 0);
        return TY_FLT;
      case MO_ABS: {
        if (t == TY_FLT) {
          a.btr_rax_63();
          return TY_FLT;
        }
        int done = a.label();
        a.test_rax_rax();
        a.jcc(CC_GE, done);
        a.neg_rax();
        a.bind(done);
        return TY_INT;
      }
      case MO_FLOOR:
      case MO_CEIL:
      case MO_TOINTEGER: {
        if (t == TY_INT) return TY_INT;
        // The truncation of the float; INT64_MIN is what cvttsd2si gives a nan or a float beyond the integers (and -2^63 itself): the
        // interpreter has those. Then floor is one less when the truncation is above the float, ceil one more when it is below (the
        // float has a fraction then, so it is within 2^52 and the step cannot wrap); tointeger wants the two equal.
        int k = finish_site();
        if (!k) return TY_NONE;
        a.movq_x_r(0, RAX);
        a.cvttsd2si(RAX, 0);
        a.cmp_rax_1();
        deopt_jump(CC_O, k);
        a.cvtsi2sd(1, RAX);
        a.ucomisd(1, 0);  // the truncation against the float
        if (op == MO_TOINTEGER) {
          deopt_jump(CC_NE, k);
          return TY_INT;
        }
        int done = a.label();
        a.jcc(op == MO_FLOOR ? CC_BE : CC_AE, done);
        if (op == MO_FLOOR) a.sub_rax_1();
        else a.add_rax_1();
        a.bind(done);
        return TY_INT;
      }
      default: {
        std::uintptr_t fn = 0;
        switch (op) {
          case MO_SIN: fn = reinterpret_cast<std::uintptr_t>(&jit_sin); break;
          case MO_COS: fn = reinterpret_cast<std::uintptr_t>(&jit_cos); break;
          case MO_TAN: fn = reinterpret_cast<std::uintptr_t>(&jit_tan); break;
          case MO_ASIN: fn = reinterpret_cast<std::uintptr_t>(&jit_asin); break;
          case MO_ACOS: fn = reinterpret_cast<std::uintptr_t>(&jit_acos); break;
          case MO_EXP: fn = reinterpret_cast<std::uintptr_t>(&jit_exp); break;
          case MO_LOG: fn = reinterpret_cast<std::uintptr_t>(&jit_log); break;
          default: break;
        }
        if (op == MO_ATAN) {  // one argument: atan2(y, 1.0)
          rax_to_xmm(0, t);
          a.mov_imm(RAX, bits_of(1.0));
          a.movq_x_r(1, RAX);
          call_dbl2(reinterpret_cast<std::uintptr_t>(&jit_atan2));
          return TY_FLT;
        }
        if (!fn) return failt("a call of a library function the code does not lower");
        rax_to_xmm(0, t);
        call_dbl2(fn);
        return TY_FLT;
      }
    }
  }

  // XMM0 = RAX and XMM1 = RCX as doubles: an integer is converted (cvtsi2sd, rounded as the C conversion), a float is moved.
  void to_xmm(int tl, int tr) {
    if (tl == TY_INT) a.cvtsi2sd(0, RAX);
    else a.movq_x_r(0, RAX);
    if (tr == TY_INT) a.cvtsi2sd(1, RCX);
    else a.movq_x_r(1, RCX);
  }

  // A call of the interpreter's function FN with the stack aligned for it. The arguments are in the registers the C ABI takes them
  // from (RDI, XMM0, XMM1), and nothing is kept in a caller-saved register across it: the pushed values are in memory, and RBX and
  // R12-R15 are callee-saved. The result is in RAX or XMM0, as the function returns it.
  void call_c(std::uintptr_t fn) {
    bool odd = (a.saved_count() + a.pushes()) % 2 == 1;  // rsp is 16-aligned at the call when the pushes that are live sum to even
    if (odd) a.sub_rsp_8();
    a.call_abs(fn);
    if (odd) a.add_rsp_8();
  }
  // A double function of two operands (xmm0, xmm1): RAX = its result, as bits.
  void call_dbl2(std::uintptr_t fn) {
    call_c(fn);
    a.movq_r_x(RAX, 0);
  }

  // A leaf is an integer or a float constant, or a local that is not captured: reading it runs no code that can change anything or
  // fail, so its read may come before or after the other operand's evaluation (the expressions of the subset assign nothing).
  bool leaf(Node* n) {
    TierView v;
    jit_view(n, v);
    return (v.kind == TierView::K_CONST && (v.k.t == T_INT || v.k.t == T_FLT)) || (v.kind == TierView::K_LOCAL && !v.flag);
  }
  // Loads the leaf N into REG (RAX or RCX) and returns its type.
  int leaf_into(Node* n, int reg) {
    TierView v;
    jit_view(n, v);
    if (v.kind == TierView::K_CONST) {
      if (v.k.t == T_FLT) {
        a.mov_imm(reg, bits_of(v.k.d));
        return TY_FLT;
      }
      a.mov_imm(reg, v.k.i);
      return TY_INT;
    }
    int r = slot_reg(v.slot, false);
    if (r < 0) return TY_NONE;
    if (is_tab(r)) return failt("a table used as a number");
    a.load(reg, r);
    return is_flt(r) ? TY_FLT : TY_INT;
  }

  // RAX = left, RCX = right (their types in TL and TR). A leaf on either side needs no push: a leaf on the right is loaded into RCX
  // after the left is evaluated, and a leaf on the left is loaded into RAX after the right is evaluated (its value moved to RCX
  // first). Only two compound operands keep the left value on the machine stack while the right one is computed.
  bool is_call(Node* n) {  // (a math library function the code runs as an operation is not a call: its kind is known)
    TierView v;
    jit_view(n, v);
    return v.kind == TierView::K_CALL && !math_op_of(v);
  }

  // Whether N reads a table: an element, a field, a length. A callee can change what it reads.
  static bool reads_table(Node* n) {
    if (!n) return false;
    TierView v;
    jit_view(n, v);
    if (v.kind == TierView::K_INDEX || v.kind == TierView::K_FIELD || v.kind == K_COLD || (v.kind == TierView::K_UNARY && v.op == OPX_LEN)) return true;
    for (Node* k : v.kids)
      if (reads_table(k)) return true;
    return false;
  }

  // FLEX: the operation is arithmetic that converts an integer operand beside a float one (not a comparison, which is exact on an
  // integer and a float): a table element beside a float leaf may then be of either kind (see index_value).
  bool binary(Node* l, Node* r, int& tl, int& tr, bool flex = false) {
    bool lc = is_call(l), rc = is_call(r);
    if (lc && rc) return fail("two calls in one operation");
    if (rc) {  // the call is the right operand: the left one is computed first, and the call expects its kind
      tl = expr_hint(l, is_float_leaf(r));
      if (tl == TY_NONE) return false;
      a.push_rax();
      tr = expr(r, tl);
      if (tr == TY_NONE) return false;
      a.mov_rcx_rax();
      a.pop_rax();
      return true;
    }
    if (lc) {  // the call is the left operand: the right one (which has no call) is computed first, and the call expects its kind
      // (only locals and constants: a table is read after the call in the interpreter, which sees what the callee stored)
      if (reads_table(r)) return fail("a table read after a call in the same operation");
      tr = expr_hint(r, is_float_leaf(l));
      if (tr == TY_NONE) return false;
      a.push_rax();
      tl = expr(l, tr);
      if (tl == TY_NONE) return false;
      a.pop_rcx();
      return true;
    }
    if (leaf(r)) {
      tl = expr_hint(l, is_float_leaf(r), flex);
      if (tl == TY_NONE) return false;
      tr = leaf_into(r, RCX);
      return tr != TY_NONE;
    }
    if (leaf(l)) {
      tr = expr_hint(r, is_float_leaf(l), flex);
      if (tr == TY_NONE) return false;
      a.mov_rcx_rax();
      tl = leaf_into(l, RAX);
      return tl != TY_NONE;
    }
    tl = expr_hint(l, is_float_leaf(r));
    if (tl == TY_NONE) return false;
    a.push_rax();
    tr = expr_hint(r, is_float_leaf(l));
    if (tr == TY_NONE) return false;
    a.mov_rcx_rax();
    a.pop_rax();
    return true;
  }

  // A call of the loop's own statements (docs/notes/ast.md, "The calls"). The function is a global, an upvalue, or a local that the loop
  // only calls. The arguments are numbers, computed into the stack area of the call and then given to the helper with the node, the
  // kind the code expects of the result (WANT: TY_INT, TY_FLT, or WANT_DISCARD), and the context. The helper returns the result's word in
  // RAX and a status in RDX: nonzero leaves the code through the site's stub, which writes the locals back (run() then raises the
  // callee's error, or finishes the statement with the call's value). The value is in RAX. A call is made once: the code stops at it
  // only after the call has run, and the interpreter goes on from there (see Code::Site, CALL).
  int call_expr(Node* n, int want) {
    TierView v;
    jit_view(n, v);
    if (v.kind != TierView::K_CALL) return failt("internal: a call expected");
    if (args_depth > 0) return failt("a call among the arguments of a call");
    if (inner_loops > 0) return failt("a call in a loop inside the loop (the loop's statements are compiled only at its own level)");
    if (levels.empty()) return failt("a call in the condition of the loop");
    if (levels.back().calls > 0) return failt("two calls in one statement");
    int m = static_cast<int>(v.kids.size()) - 1;
    if (m > kMaxCallArgs) return failt("a call with more than 16 arguments");
    if (v.multi_last) return failt("a call whose last argument is several values");
    TierView fv;
    jit_view(v.kids[0], fv);
    if (fv.kind == TierView::K_LOCAL) {
      if (declared.count(fv.slot) || written.count(fv.slot) || reg_of.count(fv.slot))
        return failt("a local used as a function that the loop also computes with or assigns");
      callee_slots.insert(fv.slot);
    } else if (fv.kind != TierView::K_GLOBAL && fv.kind != TierView::K_UPVAL) {
      return failt("a call of something other than a global, an upvalue or a local");
    }
    ++levels.back().calls;
    if (ctx_word < 0) ctx_word = new_reg(false);
    if (m > 0) a.reserve(m);
    std::int64_t fmask = 0;
    ++args_depth;
    for (int k = 0; k < m; ++k) {
      int t = expr(v.kids[static_cast<std::size_t>(k) + 1]);
      if (t == TY_NONE) {
        --args_depth;
        return TY_NONE;
      }
      if (t == TY_FLT) fmask |= std::int64_t(1) << k;
      a.store_arg(k);
    }
    --args_depth;
    int code_want = want == TY_INT ? 1 : want == TY_FLT ? 2 : 0;
    a.load(RDI, ctx_word);
    a.mov_imm(RSI, static_cast<std::int64_t>(reinterpret_cast<std::uintptr_t>(n)));
    a.mov_rr_pub(RDX, RSP);  // the arguments
    a.mov_imm(RCX, m);
    a.mov_imm(R8, code_want | (fmask << 8));
    if (fv.kind == TierView::K_GLOBAL) access(sizeof(Value), 0, true);  // the helper reads the function from the globals
    call_c(reinterpret_cast<std::uintptr_t>(&jit_call_helper));
    if (m > 0) a.release(m);
    if (!units.empty()) units.back().called = true;
    ++levels.back().done_calls;
    // The site: the locals as they are here, and the chain of the statements the interpreter runs after a call that stops the code.
    Code::Site site;
    site.kind = Code::Site::CALL;
    site.node = n;
    for (int lv = static_cast<int>(levels.size()) - 1; lv >= 0; --lv) {
      const Level& K = levels[static_cast<std::size_t>(lv)];
      std::size_t from = lv == static_cast<int>(levels.size()) - 1 ? K.idx : K.idx + 1;  // the statement itself, then the ones after it
      for (std::size_t j = from; j < K.kids->size(); ++j) site.chain.push_back((*K.kids)[j]);
    }
    for (const auto& kv : reg_of) {
      if (is_tab(kv.second)) continue;  // a table: the frame holds it
      site.bail_slots.push_back(kv.first);
      site.bail_regs.push_back(kv.second);
    }
    if (!seen_from(levels.back().log_at, site.seen)) return TY_NONE;
    sites.push_back(site);
    stubs.push_back(a.label());
    int ok = a.label();
    a.test_rdx_rdx();
    a.jcc(CC_E, ok);
    if (a.pushes() > 0) a.add_rsp(a.pushes());
    a.mov_eax_imm(static_cast<std::uint32_t>(sites.size()));
    a.jmp(stubs.back());
    a.bind(ok);
    return want == WANT_DISCARD ? TY_INT : want;
  }

  // The deopt sites (see Code::Site). A site is made for the innermost unit at the operation being generated; its number is returned
  // (0 with the failure recorded). TABLE: the site is one of a table operation, which the interpreter completes (a statement or a
  // condition continues); else the operation raises its error in the interpreter (a zero divisor). The locals written back are those of
  // reg_of now (the live-ins seen so far; the rest are added at the end), except the tables, which the frame holds.
  int new_site(bool table) {
    if (units.empty()) {  // not reached: every operation is inside a unit
      fail("internal: an operation outside a unit");
      return 0;
    }
    Unit& u = units.back();
    if (u.called) {  // the deopt would run the unit again, and the call with it
      fail("a table element or a division after a call in the same statement");
      return 0;
    }
    Code::Site s;
    s.node = u.node;
    if (!table || u.kind == U_EXPR) {
      if (table) {
        fail("internal: a table operation in an expression that is a unit of its own");
        return 0;
      }
      s.kind = Code::Site::RAISE;
      s.stmt = u.kind == U_STMT;
    } else if (u.kind == U_STMT) {
      if (u.entry == 0) {
        entries.push_back(u.cont);
        u.entry = static_cast<int>(entries.size());
      }
      s.kind = Code::Site::STMT;
      s.entry = u.entry;
    } else {
      if (u.entry_t == 0) {
        int st = a.label(), sf = a.label();
        cond_stubs.push_back(CondStub{st, u.jump_if ? u.target : u.fall});
        cond_stubs.push_back(CondStub{sf, u.jump_if ? u.fall : u.target});
        entries.push_back(st);
        u.entry_t = static_cast<int>(entries.size());
        entries.push_back(sf);
        u.entry_f = static_cast<int>(entries.size());
      }
      s.kind = Code::Site::COND;
      s.entry = u.entry_t;
      s.entry_false = u.entry_f;
    }
    for (const auto& kv : reg_of) {
      if (is_tab(kv.second)) continue;
      s.bail_slots.push_back(kv.first);
      s.bail_regs.push_back(kv.second);
    }
    s.line = line_stack.empty() ? 0 : line_stack.back();
    if (!seen_from(u.log_at, s.seen)) return 0;
    u.deopts.push_back(Unit::Deopt{sites.size(), u.lb, u.sb});
    sites.push_back(s);
    stubs.push_back(a.label());
    return static_cast<int>(sites.size());
  }

  // Leaves the code at site K when the flags satisfy CC (CC < 0: always): the values pushed so far are dropped, EAX = K, and the code goes
  // to the stub of the site, which writes the registers back.
  void deopt_jump(int cc, int k) {
    int ok = a.label();
    if (cc >= 0) a.jcc(cc ^ 1, ok);
    if (a.pushes() > 0) a.add_rsp(a.pushes());
    a.mov_eax_imm(static_cast<std::uint32_t>(k));
    a.jmp(stubs[static_cast<std::size_t>(k - 1)]);
    a.bind(ok);
  }

  // A zero divisor in RCX leaves the code (the operation raises in the interpreter).
  void zero_check() {
    int k = new_site(false);
    if (!k) return;
    a.test_rcx_rcx();
    deopt_jump(CC_E, k);
  }

  // RAX = RAX // RCX (MOD false) or RAX % RCX (MOD true), for integers, as the interpreter's helpers (nfcr_idiv, nfcr_imod) compute
  // them. The divisor is checked first (zero_check). The x86 idiv traps on INT_MIN / -1, so a divisor of -1 is special-cased: the
  // quotient is -a, the remainder 0 (what the interpreter's helpers give, with the wraparound). Otherwise idiv gives the quotient
  // rounded towards zero and the remainder with the sign of the dividend, and the floor values are one less (quotient) or the divisor
  // added (remainder) when the remainder is not zero and its sign differs from the divisor's.
  void floordiv(bool mod) {
    zero_check();
    int norm = a.label(), done = a.label();
    a.cmp_rcx_m1();
    a.jcc(CC_NE, norm);
    if (mod) a.xor_eax_eax();
    else a.neg_rax();
    a.jmp(done);
    a.bind(norm);
    a.cqo();
    a.idiv_rcx();
    if (!mod) {  // RAX = quotient, RDX = remainder
      a.test_rdx_rdx();
      a.jcc(CC_E, done);
      a.xor_rdx_rcx();  // the sign of remainder ^ divisor
      a.jcc(CC_NS, done);
      a.sub_rax_1();
    } else {  // RDX = remainder
      a.mov_rax_rdx();
      a.test_rax_rax();
      a.jcc(CC_E, done);
      a.mov_rdx_rax();
      a.xor_rdx_rcx();
      a.jcc(CC_NS, done);
      a.add_rax_rcx();
    }
    a.bind(done);
  }

  // Jumps to TARGET when the condition N has the truth value JUMP_IF (Lua's: nil and false are false, everything else true).
  bool branch(Node* n, bool jump_if, int target) {
    AtLine at(*this, n);
    Unit u = make_unit(n, U_COND);
    u.jump_if = jump_if ? 1 : 0;
    u.target = target;
    u.fall = a.label();
    int fall = u.fall;
    push_unit(u);
    bool saved = tab_ok;
    tab_ok = true;
    bool r = branch_(n, jump_if, target);
    tab_ok = saved;
    pop_unit();
    a.bind(fall);  // the code after the condition: where a false condition (a true one, for jump_if false) goes on
    return r;
  }

  // The second operand of `and` and `or`, which may not run.
  bool branch_rhs(Node* n, bool jump_if, int target) {
    std::size_t at = log.size();
    bool r = branch(n, jump_if, target);
    if (log.size() > at) unsure();
    return r;
  }

  // A numeric expression that is a unit of its own (the start and the limit of a for loop): its value is in RAX, its type is returned.
  // It raises its errors and reads no table element (a table element read is a deopt that goes on, which this unit cannot).
  int num_unit(Node* n) {
    AtLine at(*this, n);
    push_unit(make_unit(n, U_EXPR));
    bool saved = tab_ok;
    tab_ok = false;
    int t = expr(n);
    tab_ok = saved;
    pop_unit();
    return t;
  }

  bool branch_(Node* n, bool jump_if, int target) {
    if (!n) return fail("a condition that is missing");
    TierView v;
    jit_view(n, v);
    switch (v.kind) {
      case TierView::K_CMP:
        if (v.op < 0 || v.op > 5) return fail("a comparison outside the subset");
        return compare(v.kids, v.op, jump_if, target);
      case TierView::K_EQ:
        return compare(v.kids, v.flag ? 1 : 0, jump_if, target);  // CMP_NE, CMP_EQ
      case TierView::K_AND:
        if (!jump_if) return branch(v.kids[0], false, target) && branch_rhs(v.kids[1], false, target);
        {
          int skip = a.label();
          if (!branch(v.kids[0], false, skip) || !branch_rhs(v.kids[1], true, target)) return false;
          a.bind(skip);
          return true;
        }
      case TierView::K_OR:
        if (jump_if) return branch(v.kids[0], true, target) && branch_rhs(v.kids[1], true, target);
        {
          int skip = a.label();
          if (!branch(v.kids[0], true, skip) || !branch_rhs(v.kids[1], false, target)) return false;
          a.bind(skip);
          return true;
        }
      case TierView::K_UNARY:
        if (v.op == OPX_NOT) return branch(v.kids[0], !jump_if, target);
        break;  // a negation: a number
      case TierView::K_CONST: {
        bool truthy = !(v.k.t == T_NIL || v.k.t == T_FALSE);
        if (truthy == jump_if) a.jmp(target);
        return true;
      }
      case TierView::K_VAINDEX: {
        if (v.name) break;  // `name.n`: a number
        // The truth of a vararg: false for a nil (also past the end: nothing can answer for it) and for false, true otherwise.
        if (expr(v.kids[0]) != TY_INT) return fail("a vararg read at a key that is not an integer expression");
        int false_l = a.label(), end = a.label();
        if (!vararg_addr(false_l)) return false;
        a.movzx_eax_mem8(RCX);
        a.cmp_eax_imm8(T_TRUE);
        if (jump_if) {
          a.jcc(CC_AE, target);
        } else {
          a.jcc(CC_AE, end);
          a.jmp(target);
        }
        a.jmp(end);
        a.bind(false_l);
        if (!jump_if) a.jmp(target);
        a.bind(end);
        return true;
      }
      case TierView::K_INDEX: {  // a table element: its truth. A nil (a hole, or a lookup that a metatable could answer) leaves the code
        int tr = table_of(v.kids[0]);
        if (tr < 0) return false;
        if (expr(v.kids[1]) != TY_INT) return fail("a table read at a key that is not an integer expression");
        if (!elem_addr(tr)) return false;
        access(sizeof(Value), 0);  // the element's truth is read (a nil goes to the interpreter, which reads it again: see new_site)
        return truth_at_rcx(jump_if, target);
      }
      case TierView::K_FIELD: {  // a field: its truth. A nil or a missing key is false when the table has no metatable, else a deopt
        if (count::enabled()) return fail("a field, in a count run");
        int tr = table_of(v.kids[0]);
        if (tr < 0) return false;
        int absent = a.label(), true_l = a.label(), false_l = a.label(), end = a.label();
        if (!field_addr(tr, v.name, shape_of(v.kids[0]), absent)) return false;
        access(sizeof(Value), 0);
        a.movzx_eax_mem8(RCX);
        a.cmp_eax_imm8(T_TRUE);
        a.jcc(CC_AE, true_l);
        a.cmp_eax_imm8(T_FALSE);
        a.jcc(CC_E, false_l);
        a.bind(absent);
        a.cmp64_mem_imm0(RDX, kTableOff.meta);
        if (!tdeopt(CC_NE)) return false;  // (an __index may answer)
        a.jmp(false_l);
        a.bind(true_l);
        if (jump_if) a.jmp(target);
        else a.jmp(end);
        a.bind(false_l);
        if (!jump_if) a.jmp(target);
        a.bind(end);
        return true;
      }
      default:
        break;
    }
    // A number (a local, an arithmetic result) is always true: its value is computed (it cannot fail) and the jump is unconditional.
    if (expr(n) == TY_NONE) return false;
    if (jump_if) a.jmp(target);
    return true;
  }
  // The truth of the Value at RCX: a nil leaves the code (a hole or an absent key, which a metatable could answer).
  bool truth_at_rcx(bool jump_if, int target) {
    a.movzx_eax_mem8(RCX);
    int true_l = a.label(), false_l = a.label(), end = a.label();
    a.cmp_eax_imm8(T_TRUE);
    a.jcc(CC_AE, true_l);  // a tag of true, a number, a string, ...: a true value
    a.cmp_eax_imm8(T_FALSE);
    a.jcc(CC_E, false_l);
    if (!tdeopt(-1)) return false;  // nil
    a.bind(true_l);
    if (jump_if) a.jmp(target);
    else a.jmp(end);
    a.bind(false_l);
    if (!jump_if) a.jmp(target);
    a.bind(end);
    return true;
  }

  // A comparison of two operands, OP being the CMP_* index (CMP_EQ, CMP_NE, CMP_LT, CMP_LE, CMP_GT, CMP_GE). Two integers compare as
  // the integers do; two floats compare with ucomisd, where an unordered pair (a nan) makes every comparison false except ~=.
  // The comparison of an integer with a float (the operands in RAX and RCX, the left one of type TL). The interpreter compares those
  // exactly, not by converting the integer (nfcr_lt_if and its kin, and raw_equal for ==), so the code calls those functions: the
  // integer in RDI, the float in XMM0, and the result (0 or 1) in RAX. `>` and `>=` are the `<` and `<=` of the operands swapped, as
  // the interpreter has them. A `~=` is the negated `==`.
  bool mixed_compare(int tl, int op, bool jump_if, int target) {
    bool lhs_int = tl == TY_INT;
    a.mov_rr_pub(RDI, lhs_int ? RAX : RCX);
    a.movq_x_r(0, lhs_int ? RCX : RAX);
    bool neg = false;
    std::uintptr_t fn = 0;
    switch (op) {
      case CMP_EQ: fn = reinterpret_cast<std::uintptr_t>(&jit_eq); break;
      case CMP_NE: fn = reinterpret_cast<std::uintptr_t>(&jit_eq); neg = true; break;
      case CMP_LT: case CMP_GT: {  // the left operand of the `<` is the one that is first in the comparison
        bool lo_int = op == CMP_LT ? lhs_int : !lhs_int;
        fn = reinterpret_cast<std::uintptr_t>(lo_int ? &jit_lt_if : &jit_lt_fi);
        break;
      }
      default: {  // CMP_LE, CMP_GE
        bool lo_int = op == CMP_LE ? lhs_int : !lhs_int;
        fn = reinterpret_cast<std::uintptr_t>(lo_int ? &jit_le_if : &jit_le_fi);
        break;
      }
    }
    call_c(fn);
    a.test_rax_rax();
    bool when_nonzero = jump_if != neg;  // the jump is taken when the result is nonzero (else when it is zero)
    a.jcc(when_nonzero ? CC_NE : CC_E, target);
    return true;
  }

  bool compare(const std::vector<Node*>& kids, int op, bool jump_if, int target) {
    if (kids.size() != 2) return fail("a comparison without two operands");
    int tl = TY_NONE, tr = TY_NONE;
    if (!binary(kids[0], kids[1], tl, tr)) return false;
    if (tl != tr) return mixed_compare(tl, op, jump_if, target);
    if (tl == TY_INT) {
      static const int cc[] = {CC_E, CC_NE, CC_L, CC_LE, CC_G, CC_GE};
      a.cmp_rax_rcx();
      a.jcc(jump_if ? cc[op] : (cc[op] ^ 1), target);
      return true;
    }
    to_xmm(TY_FLT, TY_FLT);
    switch (op) {
      // ucomisd sets CF for "below" (and for unordered), ZF for "equal" and PF for unordered. a < b is b above a (ucomisd xmm1, xmm0):
      // above is false for an unordered pair, and so is its negation's complement, below-or-equal, taken on the false edge.
      case 2:  // CMP_LT
        a.ucomisd(1, 0);
        a.jcc(jump_if ? CC_A : CC_BE, target);
        return true;
      case 3:  // CMP_LE
        a.ucomisd(1, 0);
        a.jcc(jump_if ? CC_AE : CC_B, target);
        return true;
      case 4:  // CMP_GT
        a.ucomisd(0, 1);
        a.jcc(jump_if ? CC_A : CC_BE, target);
        return true;
      case 5:  // CMP_GE
        a.ucomisd(0, 1);
        a.jcc(jump_if ? CC_AE : CC_B, target);
        return true;
      case 0:  // CMP_EQ: equal is ZF with no PF (an unordered pair sets both)
        a.ucomisd(0, 1);
        if (jump_if) {
          int skip = a.label();
          a.jcc(CC_P, skip);
          a.jcc(CC_E, target);
          a.bind(skip);
        } else {
          a.jcc(CC_P, target);
          a.jcc(CC_NE, target);
        }
        return true;
      default:  // CMP_NE: the negation of equal
        a.ucomisd(0, 1);
        if (jump_if) {
          a.jcc(CC_P, target);
          a.jcc(CC_NE, target);
        } else {
          int skip = a.label();
          a.jcc(CC_P, skip);
          a.jcc(CC_E, target);
          a.bind(skip);
        }
        return true;
    }
  }

  bool stmt(Node* n) {
    if (!n) return fail("a statement that is missing");
    TierView v;
    jit_view(n, v);
    AtLine at(*this, v.kind == TierView::K_BLOCK ? nullptr : n);  // a block has the lines of its statements
    switch (v.kind) {
      case TierView::K_BLOCK:
        levels.push_back(Level{&v.kids, 0, 0, log.size(), log.size()});
        for (std::size_t i = 0; i < v.kids.size(); ++i) {
          levels.back().idx = i;
          levels.back().calls = 0;
          levels.back().done_calls = 0;
          levels.back().log_at = log.size();
          if (!stmt(v.kids[i])) {
            levels.pop_back();
            return false;
          }
        }
        log.resize(levels.back().log0);  // a block of the loop may not have run (a branch of an if, an inner loop)
        levels.pop_back();
        return true;
      case TierView::K_DECL:
      case TierView::K_ASSIGN: {  // a unit of its own: its stores come after all its operands (a deopt runs the statement again)
        push_unit(make_unit(n, U_STMT));
        units.back().cont = a.label();
        bool saved = tab_ok;
        tab_ok = false;  // a table element read into a local is refused (see index_value)
        bool r = v.kind == TierView::K_DECL ? decl(v) : assign(v);
        tab_ok = saved;
        int cont = units.back().cont;
        pop_unit();
        a.bind(cont);
        return r;
      }
      case TierView::K_BIND: {  // the key of a compound assignment, evaluated once into its hidden slot: a declaration of that slot
        push_unit(make_unit(n, U_STMT));
        units.back().cont = a.label();
        bool saved = tab_ok;
        tab_ok = false;
        bool r = false;
        int t = expr(v.kids[0], TY_INT);
        if (t != TY_NONE) {
          int reg = declare_reg(v.slot, t);
          if (reg >= 0) {
            a.store(reg, RAX);
            seen.insert(v.slot);
            r = true;
          }
        }
        tab_ok = saved;
        int cont = units.back().cont;
        pop_unit();
        a.bind(cont);
        return r;
      }
      case TierView::K_SETINDEX: {  // a table store: a unit of its own, and a deopt of it goes on after it (see setindex)
        push_unit(make_unit(n, U_STMT));
        units.back().cont = a.label();
        bool saved = tab_ok;
        tab_ok = true;
        bool r = setindex(v);
        tab_ok = saved;
        int cont = units.back().cont;
        pop_unit();
        a.bind(cont);
        return r;
      }
      case K_COLD:  // a store that has not run yet
        return cold_site(n);
      case K_SETFIELD: {  // a store to a field: a unit of its own, as a store to an element (see setfield)
        push_unit(make_unit(n, U_STMT));
        units.back().cont = a.label();
        bool saved = tab_ok;
        tab_ok = true;
        bool r = setfield(v);
        tab_ok = saved;
        int cont = units.back().cont;
        pop_unit();
        a.bind(cont);
        return r;
      }
      case TierView::K_IF:
        return conditional(v);
      case TierView::K_WHILE:
      case TierView::K_REPEAT:
      case TierView::K_FOR: {  // a loop inside the loop: its statements take no call (inner_loops)
        ++inner_loops;
        bool r = v.kind == TierView::K_WHILE ? while_loop(v) : v.kind == TierView::K_REPEAT ? repeat_loop(v) : for_loop(v);
        --inner_loops;
        return r;
      }
      case TierView::K_CONTINUE:
        if (conts.empty()) return fail("a continue outside a loop");
        a.jmp(conts.back());
        return true;
      case TierView::K_BREAK:
        if (breaks.empty()) return fail("a break outside a loop");
        a.jmp(breaks.back());
        return true;
      case TierView::K_RETURN:
        return fail("a return inside the loop");
      case TierView::K_CALL: {  // a call whose result is not used: no kind to check
        push_unit(make_unit(n, U_STMT));
        int t = call_expr(n, WANT_DISCARD);
        pop_unit();
        return t != TY_NONE;
      }
      default:
        return fail("a statement outside the subset");
    }
  }

  bool decl(const TierView& v) {
    if (v.captured) return fail("a local captured by a closure");
    if (v.kids.size() != v.slots.size()) return fail("a local declared without one value per name");  // a last call is cut to one value
    if (v.slots.size() == 1 && is_tab_expr(v.kids[0])) return decl_table(v.slots[0], v.kids[0]);
    if (v.slots.size() == 1) {  // one local: its value goes straight to its register (a call's value is an integer, or the interpreter goes on)
      int t = expr(v.kids[0], TY_INT);
      if (t == TY_NONE) return false;
      int r = declare_reg(v.slots[0], t);
      if (r < 0) return false;
      a.store(r, RAX);
      seen.insert(v.slots[0]);
      return true;
    }
    std::vector<int> ts;
    for (Node* k : v.kids) {
      int t = expr(k, TY_INT);
      if (t == TY_NONE) return false;
      ts.push_back(t);
      a.push_rax();
    }
    for (std::size_t i = v.slots.size(); i-- > 0;) {
      a.pop_rax();
      int r = declare_reg(v.slots[i], ts[i]);
      if (r < 0) return false;
      a.store(r, RAX);
    }
    for (int s : v.slots) seen.insert(s);
    return true;
  }

  // Stores RAX (of type T) into the local of word R: its type must be the local's.
  bool store_typed(int r, int t) {
    if (is_tab(r)) return fail("an assignment to a table local");
    if ((t == TY_FLT) != is_flt(r)) return fail("an assignment that changes the type of a local (an integer and a float)");
    a.store(r, RAX);
    return true;
  }

  bool assign(const TierView& v) {
    if (v.captured) return fail("an assignment to a captured local, an upvalue, a global or a field");
    for (int t : v.tkinds)
      if (t != TierView::T_LOCAL) return fail("an assignment to a captured local, an upvalue, a global or a field");
    if (v.kids.size() != v.slots.size()) return fail("an assignment of other than one value per target");  // a last call is cut to one value
    std::vector<int> rs;  // the word of each target (a call's value has the kind of its target)
    for (int slot : v.slots) {
      int r = slot_reg(slot, true);
      if (r < 0) return false;
      rs.push_back(r);
    }
    if (v.slots.size() == 1 && is_tab(rs[0])) return assign_table(v.slots[0], rs[0], v.kids[0]);
    if (v.slots.size() == 1) {  // one target: its value goes straight to its word
      int t = expr(v.kids[0], is_flt(rs[0]) ? TY_FLT : TY_INT);
      if (t == TY_NONE) return false;
      return store_typed(rs[0], t);
    }
    std::vector<int> ts;
    for (std::size_t i = 0; i < v.kids.size(); ++i) {
      int t = expr(v.kids[i], is_flt(rs[i]) ? TY_FLT : TY_INT);
      if (t == TY_NONE) return false;
      ts.push_back(t);
      a.push_rax();
    }
    for (std::size_t i = v.slots.size(); i-- > 0;) {
      a.pop_rax();
      if (!store_typed(rs[i], ts[i])) return false;
    }
    return true;
  }

  bool conditional(const TierView& v) {
    int end = a.label();
    for (std::size_t i = 0; i < v.kids.size(); ++i) {
      int next = a.label();
      if (!branch(v.kids[i], false, next) || !stmt(v.blocks[i])) return false;
      a.jmp(end);
      a.bind(next);
    }
    if (v.els && !stmt(v.els)) return false;
    a.bind(end);
    return true;
  }

  bool while_loop(const TierView& v) {
    int top = a.label(), exit = a.label();
    a.enter_loop();
    a.bind(top);
    if (!tierup_check()) return false;
    if (!branch(v.cond, false, exit)) return false;
    breaks.push_back(exit);
    int cont = gc_word >= 0 ? a.label() : top;  // a `continue` passes the safe point of the edge too
    conts.push_back(cont);
    if (!stmt(v.blocks[0])) return false;
    conts.pop_back();
    breaks.pop_back();
    if (gc_word >= 0) {
      a.bind(cont);
      safepoint();
    }
    a.jmp(top);
    a.bind(exit);
    a.leave_loop();
    return true;
  }

  bool repeat_loop(const TierView& v) {
    int top = a.label(), exit = a.label();
    a.enter_loop();
    a.bind(top);
    if (!tierup_check()) return false;
    breaks.push_back(exit);
    int cont = a.label();
    conts.push_back(cont);
    if (!stmt(v.blocks[0])) return false;
    conts.pop_back();
    breaks.pop_back();
    a.bind(cont);
    if (!branch(v.cond, true, exit)) return false;
    safepoint();
    a.jmp(top);
    a.bind(exit);
    a.leave_loop();
    return true;
  }

  // The count and the variable of an integer loop (Lua 5.4's forprep and nfcr_forcount: the iterations after the first one).
  // HI is the next value, HC the count, HS the step (a register) or the constant STEP_CONST when HS < 0.
  void loop_tail(int hi, int hc, int hs, std::int64_t step_const, int top, int done) {
    a.load(RAX, hc);
    a.cmp_rax_0();
    a.jcc(CC_E, done);  // count == 0: this was the last iteration
    a.sub_rax_1();
    a.store(hc, RAX);
    a.load(RAX, hi);
    if (hs >= 0) a.load(RCX, hs);
    else a.mov_imm(RCX, step_const);
    a.add_rax_rcx();
    a.store(hi, RAX);
    safepoint();  // (the interpreter's loop has none after its last iteration)
    a.jmp(top);
  }

  // A numeric `for` inside the loop. The step is a numeric constant, not zero (the interpreter's NumForNode decides the kind of the
  // loop from its start and step: an integer loop when both are integers, a float loop otherwise, see float_for).
  bool for_loop(const TierView& v) {
    if (v.captured) return fail("a loop variable captured by a closure");
    bool step_flt = false;
    std::int64_t step = 1;
    double dstep = 1.0;
    if (v.kids.size() == 3 && v.kids[2]) {
      TierView sv;
      jit_view(v.kids[2], sv);
      if (sv.kind != TierView::K_CONST || (sv.k.t != T_INT && sv.k.t != T_FLT)) return fail("a for loop whose step is not a numeric constant");
      if (sv.k.t == T_INT) {
        step = sv.k.i;
        dstep = static_cast<double>(step);
      } else {
        step_flt = true;
        dstep = sv.k.d;
      }
      if (step_flt ? dstep == 0 : step == 0) return fail("a for loop with a step of zero (an error the interpreter reports)");
    }
    int ty = num_unit(v.kids[0]);  // the start, in RAX
    if (ty == TY_NONE) return false;
    if (ty == TY_INT && !step_flt) return int_for(v, step);
    return float_for(v, ty, dstep);
  }

  // An integer loop (the start in RAX). Its limit is an integer, or a float that nfcr_forlimit clips (a loop it does not run is skipped).
  bool int_for(const TierView& v, std::int64_t step) {
    int done = a.label(), top = a.label();
    int hi = new_reg(false);
    a.store(hi, RAX);
    int tl = num_unit(v.kids[1]);
    if (tl == TY_NONE) return false;
    int hl = new_reg(false), hc = new_reg(false);
    if (tl == TY_FLT) {  // RAX is the float limit: the call clips it (JitLimit: RAX the limit, RDX whether the loop runs)
      a.movq_x_r(0, RAX);
      a.mov_imm(RDI, step);
      call_c(reinterpret_cast<std::uintptr_t>(&jit_forlimit));
      a.test_rdx_rdx();
      a.jcc(CC_E, done);
    }
    a.store(hl, RAX);
    a.load(RAX, hi);
    a.load(RCX, hl);
    a.cmp_rax_rcx();
    a.jcc(step > 0 ? CC_G : CC_L, done);  // start beyond the limit: the loop does not run
    if (step > 0) {
      a.load(RAX, hl);
      a.load(RCX, hi);
      a.sub_rax_rcx();  // limit - start (unsigned, as the interpreter's)
      if (step != 1) {
        a.mov_imm(RCX, step);
        a.xor_edx_edx();
        a.div_rcx();
      }
    } else {
      a.load(RAX, hi);
      a.load(RCX, hl);
      a.sub_rax_rcx();  // start - limit
      a.mov_imm(RCX, static_cast<std::int64_t>(static_cast<std::uint64_t>(-(step + 1)) + 1u));
      a.xor_edx_edx();
      a.div_rcx();
    }
    a.store(hc, RAX);
    int var = declare_reg(v.slots[0], TY_INT);
    if (var < 0) return false;
    seen.insert(v.slots[0]);
    a.enter_loop();
    a.bind(top);
    a.load(RAX, hi);
    a.store(var, RAX);
    breaks.push_back(done);
    int cont = a.label();
    conts.push_back(cont);
    if (!stmt(v.blocks[0])) return false;
    conts.pop_back();
    breaks.pop_back();
    a.bind(cont);
    loop_tail(hi, hc, -1, step, top, done);
    a.bind(done);
    a.leave_loop();
    return true;
  }

  // A float loop (the start in RAX, of type TY; the step is DSTEP, a constant). Its values are doubles: the start, the limit and the
  // step are converted to them, as the interpreter does (num_d), and the variable is a float.
  bool float_for(const TierView& v, int ty, double dstep) {
    int hi = new_reg(true), hl = new_reg(true), hs = new_reg(true);
    to_flt_rax(ty);
    a.store(hi, RAX);
    int tl = num_unit(v.kids[1]);
    if (tl == TY_NONE) return false;
    to_flt_rax(tl);
    a.store(hl, RAX);
    a.mov_imm(RAX, bits_of(dstep));
    a.store(hs, RAX);
    int var = declare_reg(v.slots[0], TY_FLT);
    if (var < 0) return false;
    seen.insert(v.slots[0]);
    int done = a.label(), top = a.label();
    a.enter_loop();
    first_skip(hi, hl, hs, done);
    a.bind(top);
    a.load(RAX, hi);
    a.store(var, RAX);
    breaks.push_back(done);
    int cont = a.label();
    conts.push_back(cont);
    if (!stmt(v.blocks[0])) return false;
    conts.pop_back();
    breaks.pop_back();
    a.bind(cont);
    fincrement(hi, hs);
    safepoint();  // (the interpreter's float loop has it before its test)
    next_continue(hi, hl, hs, top);
    a.bind(done);
    a.leave_loop();
    return true;
  }

  // RAX = the float value of RAX when its type is an integer (converted as the interpreter's num_d does).
  void to_flt_rax(int ty) {
    if (ty != TY_INT) return;
    a.cvtsi2sd(0, RAX);
    a.movq_r_x(RAX, 0);
  }
  // xmmX = the float word W (through RAX).
  void fload(int x, int w) {
    a.load(RAX, w);
    a.movq_x_r(x, RAX);
  }
  // idx += step (the word HI).
  void fincrement(int hi, int hs) {
    fload(0, hi);
    fload(1, hs);
    a.sd_op(a.in.addsd, 0, 1);
    a.movq_r_x(RAX, 0);
    a.store(hi, RAX);
  }
  // The first iteration of a float loop does not run when (0 < step ? limit < idx : idx < limit) (the interpreter's test, which a nan
  // does not satisfy: the body runs once for it). Jumps to DONE then.
  void first_skip(int hi, int hl, int hs, int done) {
    int neg = a.label(), run = a.label();
    fload(0, hs);
    a.zero_x(2);
    a.ucomisd(0, 2);
    a.jcc(CC_BE, neg);  // not 0 < step (a nan step too)
    fload(0, hi);
    fload(1, hl);
    a.ucomisd(0, 1);
    a.jcc(CC_A, done);  // idx > limit
    a.jmp(run);
    a.bind(neg);
    fload(0, hl);
    fload(1, hi);
    a.ucomisd(0, 1);
    a.jcc(CC_A, done);  // limit > idx
    a.bind(run);
  }
  // After an iteration the loop goes on at TOP while (0 < step ? idx <= limit : limit <= idx) holds, and falls through otherwise (the
  // interpreter's condition; a nan makes it false).
  void next_continue(int hi, int hl, int hs, int top) {
    int neg = a.label(), end = a.label();
    fload(0, hs);
    a.zero_x(2);
    a.ucomisd(0, 2);
    a.jcc(CC_BE, neg);
    fload(0, hl);
    fload(1, hi);
    a.ucomisd(0, 1);
    a.jcc(CC_AE, top);  // limit >= idx
    a.jmp(end);
    a.bind(neg);
    fload(0, hi);
    fload(1, hl);
    a.ucomisd(0, 1);
    a.jcc(CC_AE, top);  // idx >= limit
    a.bind(end);
  }
};

// The loop itself: a `while`, a `repeat`, or the numeric `for` the takeover starts in (its state comes in the registers).
bool top_level(Gen& g, Node* loop, int kind, Code& code) {
  TierView v;
  jit_view(loop, v);
  g.collect(loop);
  if (g.grow_ok && (g.may_alloc || g.stress)) g.gc_word = g.new_reg(false);  // (not in a count run: its code is as it was)
  Gen::AtLine at(g, loop);  // the prologue, the loop's own test and step, the exits and the stubs are the loop header's line
  g.a.prologue();
  // The entries (see Code::Site): the prologue jumps to the dispatch at the end of the code, which goes to the top of the loop (entry 0)
  // or to the continuation of the entry ESI holds.
  int dispatch = g.a.label(), top0 = g.a.label();
  g.a.jmp(dispatch);
  g.a.bind(top0);
  if (kind == TierLoopState::FOR_INT) {
    if (v.kind != TierView::K_FOR) return g.fail("a loop that is not a numeric for");
    if (v.captured) return g.fail("a loop variable captured by a closure");
    int hi = g.new_reg(false), hc = g.new_reg(false), hs = g.new_reg(false);
    code.state_regs[0] = hi;
    code.state_regs[1] = hc;
    code.state_regs[2] = hs;
    int var = g.declare_reg(v.slots[0], TY_INT);
    if (var < 0) return false;
    g.seen.insert(v.slots[0]);
    int done = g.a.label(), top = g.a.label();
    g.a.enter_loop();
    g.a.bind(top);
    if (!g.tierup_check()) return false;
    g.a.load(RAX, hi);
    g.a.store(var, RAX);
    g.breaks.push_back(done);
    int cont = g.a.label();
    g.conts.push_back(cont);
    if (!g.stmt(v.blocks[0])) return false;
    g.conts.pop_back();
    g.breaks.pop_back();
    g.a.bind(cont);
    g.loop_tail(hi, hc, hs, 0, top, done);
    g.a.bind(done);
    g.a.leave_loop();
  } else if (kind == TierLoopState::FOR_FLT) {
    if (v.kind != TierView::K_FOR) return g.fail("a loop that is not a numeric for");
    if (v.captured) return g.fail("a loop variable captured by a closure");
    // The state of a float loop at the top of an iteration: the next value, the limit and the step, all doubles. The entry (from the
    // start, as the interpreter's test passed, or after an iteration) takes the plain condition: the takeover never has a nan start or
    // limit, and for numbers that are not nan the plain condition is the interpreter's first test.
    int hi = g.new_reg(true), hl = g.new_reg(true), hs = g.new_reg(true);
    code.state_regs[0] = hi;
    code.state_regs[1] = hl;
    code.state_regs[2] = hs;
    int var = g.declare_reg(v.slots[0], TY_FLT);
    if (var < 0) return false;
    g.seen.insert(v.slots[0]);
    int done = g.a.label(), top = g.a.label(), check = g.a.label();
    g.a.enter_loop();
    g.a.jmp(check);
    g.a.bind(top);
    if (!g.tierup_check()) return false;
    g.a.load(RAX, hi);
    g.a.store(var, RAX);
    g.breaks.push_back(done);
    int cont = g.a.label();
    g.conts.push_back(cont);
    if (!g.stmt(v.blocks[0])) return false;
    g.conts.pop_back();
    g.breaks.pop_back();
    g.a.bind(cont);
    g.fincrement(hi, hs);
    g.safepoint();
    g.a.bind(check);
    g.next_continue(hi, hl, hs, top);
    g.a.bind(done);
    g.a.leave_loop();
  } else if (kind == TierLoopState::WHILE && v.kind == TierView::K_WHILE) {
    if (!g.while_loop(v)) return false;
  } else if (kind == TierLoopState::REPEAT && v.kind == TierView::K_REPEAT) {
    code.until = v.cond;  // the interpreter's test, when a call finishes an iteration (see Code::Site, CALL)
    if (!g.repeat_loop(v)) return false;
  } else {
    return g.fail("a loop kind the JIT does not take over");
  }
  // The write-back: every exit of the loop (the end of the loop, its breaks) comes here, and the live-ins it assigns go back to REGS
  // (run() copies them to the frame). A word in memory is already there; an allocated one is stored from its register.
  for (std::size_t k = 0; k < g.in_slots.size(); ++k)
    if (g.written.count(g.in_slots[k])) g.a.spill(g.in_regs[k]);
  g.a.epilogue();
  // The deopt stubs (a zero divisor jumps to the stub of its site, with the site in EAX and its pushes dropped): the locals of the site
  // go back to REGS (an allocated one from its register; the others are in memory already), then the registers are restored and the
  // code returns the site. Nothing else is written: the statement the site names is run by the interpreter from this state.
  // The live-ins are all in the stubs: one first used after a site in the text can be assigned before the site is reached again.
  // Every allocated word goes back to REGS, so that the code can be entered again from any site (the entries reload them).
  for (std::size_t k = 0; k < g.sites.size(); ++k) {
    g.a.bind(g.stubs[k]);
    for (int w = 0; w < g.nregs; ++w) g.a.spill(w);
    g.a.restore_ret();
  }
  if (g.tierup_stub >= 0) {  // the tier-up: every word back to REGS (the for loop's state too), then leave with kTierUpSite
    g.a.bind(g.tierup_stub);
    for (int w = 0; w < g.nregs; ++w) g.a.spill(w);
    g.a.mov_eax_imm(static_cast<std::uint32_t>(kTierUpSite));
    g.a.restore_ret();
  }
  for (const Gen::CondStub& cs : g.cond_stubs) {
    g.a.bind(cs.label);
    g.a.jmp(cs.target);
  }
  g.a.bind(dispatch);
  for (std::size_t e = 0; e < g.entries.size(); ++e) {
    g.a.cmp_esi_imm32(static_cast<std::uint32_t>(e + 1));
    g.a.jcc(CC_E, g.entries[e]);
  }
  g.a.jmp(top0);
  return g.ok;
}

// ---- the counters (Code::counts; docs/notes/ast.md, "JIT counts") ----
//
// The code is generated as it is without them; add_counters then lays it out again with an update before the first instruction of each
// segment, and moves every jump (all are rel32 fields with a label, Asm::fix_list; the code has no other pc-relative operand and no
// data) so that a jump to a segment's start lands on its update. The update is `add qword [rip + counter], 1` (8 bytes), which writes
// the flags. Where the flags may be live (an instruction of the segment reads them before one writes them: a second conditional jump
// on one comparison, `jp` then `jne` after ucomisd, is the usual case), it is `mov r11, [rip + c]; lea r11, [r11 + 1];
// mov [rip + c], r11` instead, which leaves them alone (R11 is the one register the encoder never uses). The decision reads the bytes
// (flags_live): an instruction it does not know counts as reading them.

enum FlagUse { F_READ, F_WRITE, F_NEUTRAL, F_JMP, F_STOP, F_UNKNOWN };

// What the instruction at P (LEN bytes) does with the flags; TARGET: a jump's destination, as an offset from P's end.
static FlagUse flag_use(const std::uint8_t* p, std::size_t len, long& rel) {
  std::size_t i = 0;
  while (i < len && (p[i] == 0x66 || p[i] == 0xF2 || p[i] == 0xF3)) ++i;
  if (i < len && (p[i] & 0xF0) == 0x40) ++i;  // REX
  if (i >= len) return F_UNKNOWN;
  std::uint8_t op = p[i];
  int reg = i + 1 < len ? (p[i + 1] >> 3) & 7 : -1;
  if (op == 0x0F) {
    if (i + 1 >= len) return F_UNKNOWN;
    std::uint8_t o2 = p[i + 1];
    int reg2 = i + 2 < len ? (p[i + 2] >> 3) & 7 : -1;
    if ((o2 & 0xF0) == 0x80 || (o2 & 0xF0) == 0x90 || (o2 & 0xF0) == 0x40) return F_READ;  // jcc, setcc, cmovcc
    if (o2 == 0x2E || o2 == 0x2F || o2 == 0xAF) return F_WRITE;                          // ucomisd, comisd, imul
    if (o2 == 0xB6 || o2 == 0xB7 || o2 == 0xBE || o2 == 0xBF || o2 == 0x6E || o2 == 0x7E || o2 == 0x2A || o2 == 0x2C ||
        o2 == 0x2D || o2 == 0x10 || o2 == 0x11 || o2 == 0x28 || o2 == 0x29 || (o2 >= 0x51 && o2 <= 0x5F))
      return F_NEUTRAL;  // movzx/movsx, movq, conversions, moves and arithmetic of SSE
    if (o2 == 0xBA && reg2 >= 4) return F_NEUTRAL;  // bt/bts/btr/btc: CF only (a later reader of the others reads older ones)
    if (o2 == 0x0B) return F_STOP;                   // ud2
    return F_UNKNOWN;
  }
  if ((op & 0xF0) == 0x70) return F_READ;
  if (op < 0x40 && (op & 7) < 6) return ((op >> 3) == 2 || (op >> 3) == 3) ? F_READ : F_WRITE;  // adc, sbb; add or and sub xor cmp
  if (op == 0x80 || op == 0x81 || op == 0x83) return (reg == 2 || reg == 3) ? F_READ : F_WRITE;
  if (op == 0x84 || op == 0x85 || op == 0xA8 || op == 0xA9) return F_WRITE;  // test
  if (op == 0xF6 || op == 0xF7) return reg == 2 ? F_NEUTRAL : F_WRITE;      // not; test neg mul imul div idiv
  if (op == 0xD1) return (reg == 2 || reg == 3) ? F_READ : (reg >= 4 ? F_WRITE : F_NEUTRAL);
  if (op == 0xC1) return (reg == 2 || reg == 3) ? F_READ : (reg >= 4 && (p[len - 1] & 63) ? F_WRITE : F_NEUTRAL);
  if (op == 0xD3) return (reg == 2 || reg == 3) ? F_READ : F_NEUTRAL;  // by CL: a count of 0 leaves the flags
  if ((op >= 0x88 && op <= 0x8B) || op == 0x8D || op == 0xC6 || op == 0xC7 || (op >= 0xB0 && op <= 0xBF) ||
      (op >= 0x50 && op <= 0x5F) || op == 0x63 || op == 0x90 || op == 0x98 || op == 0x99)
    return F_NEUTRAL;  // mov, lea, push, pop, movsxd, nop, cdqe, cqo
  if (op == 0x9C || op == 0x9F) return F_READ;   // pushf, lahf
  if (op == 0x9D || op == 0x9E) return F_WRITE;  // popf, sahf
  if (op == 0xE8) return F_WRITE;                // call: the flags after it are the callee's
  if (op == 0xFF) return reg == 2 ? F_WRITE : (reg == 0 || reg == 1 ? F_NEUTRAL : F_UNKNOWN);  // call r/m; inc, dec (not CF)
  if (op == 0xE9 && len - i == 5) {
    std::int32_t r;
    std::memcpy(&r, p + i + 1, 4);
    rel = r;
    return F_JMP;
  }
  if (op == 0xC3) return F_STOP;  // ret: the flags are not part of what a function returns
  return F_UNKNOWN;
}

// Whether the flags may be live at offset AT of CODE: an instruction reached from AT reads them before one writes them (a jump is
// followed; an instruction flag_use does not know counts as a reader).
static bool flags_live(const std::vector<std::uint8_t>& code, const std::vector<std::uint32_t>& starts, std::size_t at) {
  std::set<std::size_t> seen;
  while (at < code.size() && seen.insert(at).second) {
    auto it = std::lower_bound(starts.begin(), starts.end(), static_cast<std::uint32_t>(at));
    if (it == starts.end() || *it != at) return true;
    std::size_t end = it + 1 == starts.end() ? code.size() : *(it + 1);
    long rel = 0;
    switch (flag_use(code.data() + at, end - at, rel)) {
      case F_READ:
      case F_UNKNOWN: return true;
      case F_WRITE:
      case F_STOP: return false;
      case F_NEUTRAL: at = end; break;
      case F_JMP: at = static_cast<std::size_t>(static_cast<long>(end) + rel); break;
    }
  }
  return false;
}

// The name of a helper the code calls, for the counts' call records (the helpers are local to this file: no symbol names them).
static const char* helper_name(std::uintptr_t fn) {
  static const struct {
    std::uintptr_t fn;
    const char* name;
  } helpers[] = {
      {reinterpret_cast<std::uintptr_t>(&jit_call_helper), "nfcast::jit::jit_call_helper"},
      {reinterpret_cast<std::uintptr_t>(&jit_pow), "nfcast::jit::jit_pow"},
      {reinterpret_cast<std::uintptr_t>(&jit_fmod), "nfcast::jit::jit_fmod"},
      {reinterpret_cast<std::uintptr_t>(&jit_fidiv), "nfcast::jit::jit_fidiv"},
      {reinterpret_cast<std::uintptr_t>(&jit_lt_if), "nfcast::jit::jit_lt_if"},
      {reinterpret_cast<std::uintptr_t>(&jit_lt_fi), "nfcast::jit::jit_lt_fi"},
      {reinterpret_cast<std::uintptr_t>(&jit_le_if), "nfcast::jit::jit_le_if"},
      {reinterpret_cast<std::uintptr_t>(&jit_le_fi), "nfcast::jit::jit_le_fi"},
      {reinterpret_cast<std::uintptr_t>(&jit_eq), "nfcast::jit::jit_eq"},
      {reinterpret_cast<std::uintptr_t>(&jit_forlimit), "nfcast::jit::jit_forlimit"},
      {reinterpret_cast<std::uintptr_t>(&jit_sin), "nfcast::jit::jit_sin"},
      {reinterpret_cast<std::uintptr_t>(&jit_cos), "nfcast::jit::jit_cos"},
      {reinterpret_cast<std::uintptr_t>(&jit_tan), "nfcast::jit::jit_tan"},
      {reinterpret_cast<std::uintptr_t>(&jit_asin), "nfcast::jit::jit_asin"},
      {reinterpret_cast<std::uintptr_t>(&jit_acos), "nfcast::jit::jit_acos"},
      {reinterpret_cast<std::uintptr_t>(&jit_exp), "nfcast::jit::jit_exp"},
      {reinterpret_cast<std::uintptr_t>(&jit_log), "nfcast::jit::jit_log"},
      {reinterpret_cast<std::uintptr_t>(&jit_atan2), "nfcast::jit::jit_atan2"},
      {reinterpret_cast<std::uintptr_t>(&jit_cfmod), "nfcast::jit::jit_cfmod"},
      {reinterpret_cast<std::uintptr_t>(&jit_store_helper), "nfcast::jit::jit_store_helper"},
      {reinterpret_cast<std::uintptr_t>(&jit_tab_len), "nfcast::jit::jit_tab_len"},
  };
  for (const auto& h : helpers)
    if (h.fn == fn) return h.name;
  return nullptr;
}

struct Counted {
  std::vector<std::uint8_t> b;
  std::vector<std::uint32_t> starts;
  std::vector<Code::PcLine> lines;
  std::size_t counters_at = 0;  // the offset of the counters in the mapping (a page boundary after the code)
  std::uint32_t nseg = 0, flag_safe = 0;
  std::vector<Code::CountInsn> insns;
  std::vector<Code::CountCall> calls;
};

// The code of A (finished: its rel32 fields patched) laid out again with a counter update before each segment (see above). PAGE: the
// page size (the counters start at the first page boundary after the code).
static void add_counters(const Asm& a, std::size_t page, Counted& out) {
  const std::vector<std::uint8_t>& b = a.b;
  const std::vector<std::uint32_t>& st = a.starts;
  std::vector<std::pair<std::size_t, int>> fixes = a.fix_list();
  const std::vector<long>& lab = a.label_offsets();
  // The segment starts: the entry, every jump target, and the instruction after every jump (conditional or not) and return.
  std::set<std::size_t> seg = {0};
  for (const auto& f : fixes) seg.insert(static_cast<std::size_t>(lab[static_cast<std::size_t>(f.second)]));
  for (std::size_t k = 0; k < st.size(); ++k) {
    std::size_t at = st[k], end = k + 1 < st.size() ? st[k + 1] : b.size();
    long rel = 0;
    FlagUse u = flag_use(b.data() + at, end - at, rel);
    bool jcc = b[at] == 0x0F && end - at >= 2 && (b[at + 1] & 0xF0) == 0x80;
    if ((jcc || u == F_JMP || u == F_STOP) && end < b.size()) seg.insert(end);
  }
  std::vector<std::size_t> starts(seg.begin(), seg.end());
  std::vector<int> form(starts.size());  // the bytes of each update: 8 (add) or 18 (through R11)
  for (std::size_t i = 0; i < starts.size(); ++i) form[i] = flags_live(b, st, starts[i]) ? 18 : 8;
  // NEW_AT(o, incl): the offset in the new code of the old offset O: before the update at O (a jump target), or after it (the instruction).
  std::vector<std::size_t> before(starts.size() + 1, 0);
  for (std::size_t i = 0; i < starts.size(); ++i) before[i + 1] = before[i] + static_cast<std::size_t>(form[i]);
  auto new_at = [&](std::size_t o, bool incl) {
    std::size_t n = static_cast<std::size_t>(std::lower_bound(starts.begin(), starts.end(), o) - starts.begin());
    if (incl && n < starts.size() && starts[n] == o) ++n;
    return o + before[n];
  };
  std::size_t total = b.size() + before[starts.size()];
  out.counters_at = (total + page - 1) / page * page;
  out.nseg = static_cast<std::uint32_t>(starts.size());
  // The lines of the old code, to name each instruction.
  auto line_at = [&](std::size_t o) {
    int line = 0;
    for (const Code::PcLine& pl : a.lines)
      if (pl.pc <= o) line = pl.line;
      else break;
    return line;
  };
  std::size_t si = 0, ai = 0;  // AI: the next of a.accesses (ascending)
  for (std::size_t k = 0; k < st.size(); ++k) {
    std::size_t at = st[k], end = k + 1 < st.size() ? st[k + 1] : b.size();
    if (si < starts.size() && starts[si] == at) {  // the update of segment SI
      std::int64_t cnt = static_cast<std::int64_t>(out.counters_at + 8 * si);
      // M on the counter: its displacement is from the end of the instruction, whose length does not depend on it
      auto put = [&](const x86::Mnemonic& m, auto operands) {
        std::size_t at0 = out.b.size();
        out.starts.push_back(static_cast<std::uint32_t>(at0));
        x86::encode(out.b, m, operands(0));
        std::int64_t d = cnt - static_cast<std::int64_t>(out.b.size());
        out.b.resize(at0);
        x86::encode(out.b, m, operands(d));
      };
      if (form[si] == 8) {
        put(a.in.addq, [](std::int64_t d) { return Operands{imm(1), x86::rip(d)}; });
      } else {
        ++out.flag_safe;
        put(a.in.movq, [](std::int64_t d) { return Operands{x86::rip(d), r64(R11)}; });
        put(a.in.leaq, [](std::int64_t) { return Operands{mem(R11, 1), r64(R11)}; });
        put(a.in.movq, [](std::int64_t d) { return Operands{r64(R11), x86::rip(d)}; });
      }
      ++si;
    }
    std::uint32_t here = static_cast<std::uint32_t>(out.b.size());
    out.starts.push_back(here);
    int line = line_at(at);
    Code::CountInsn ci{here, static_cast<std::uint32_t>(si - 1), line};
    for (; ai < a.accesses.size() && a.accesses[ai].at <= at; ++ai) {
      ci.lb += a.accesses[ai].lb;
      ci.sb += a.accesses[ai].sb;
      ci.dup_lb += a.accesses[ai].dup_lb;
    }
    out.insns.push_back(ci);
    // a call of an absolute address: `mov rax, imm64` (48 B8) right before `call rax` (FF D0)
    if (end - at == 2 && b[at] == 0xFF && b[at + 1] == 0xD0 && k > 0 && at - st[k - 1] == 10 && b[st[k - 1]] == 0x48 &&
        b[st[k - 1] + 1] == 0xB8) {
      std::uint64_t fn;
      std::memcpy(&fn, b.data() + st[k - 1] + 2, 8);
      out.calls.push_back(Code::CountCall{static_cast<std::uint32_t>(si - 1), line, static_cast<std::uintptr_t>(fn),
                                          helper_name(static_cast<std::uintptr_t>(fn))});
    }
    out.b.insert(out.b.end(), b.begin() + static_cast<long>(at), b.begin() + static_cast<long>(end));
  }
  // The jumps, to their labels' new places (a segment start: its update).
  for (const auto& f : fixes) {
    std::size_t at = new_at(f.first, true);  // inside an instruction: after the update before it
    std::size_t target = new_at(static_cast<std::size_t>(lab[static_cast<std::size_t>(f.second)]), false);
    std::int32_t rel = static_cast<std::int32_t>(static_cast<long>(target) - static_cast<long>(at + 4));
    for (int q = 0; q < 4; ++q) out.b[at + static_cast<std::size_t>(q)] = static_cast<std::uint8_t>((static_cast<std::uint32_t>(rel) >> (8 * q)) & 0xFF);
  }
  // The lines: a line that starts at a segment start covers its update too.
  for (const Code::PcLine& pl : a.lines)
    if (pl.pc < b.size()) out.lines.push_back(Code::PcLine{static_cast<std::uint32_t>(new_at(pl.pc, false)), pl.line});
}

// What the readers of the code get (Code::name, code_bytes, insn_starts, pc_lines): the encoder's marks of the BYTES it emitted.
void describe(Code& c, const Gen& g, const Node* loop, int kind, const Frame& f, std::size_t bytes, int version) {
  const char* what = kind == TierLoopState::FOR_INT   ? "for loop"
                     : kind == TierLoopState::FOR_FLT ? "float for loop"
                     : kind == TierLoopState::WHILE   ? "while loop"
                                                      : "repeat loop";
  const Proto* p = f.cl ? f.cl->proto : nullptr;
  c.name = std::string(what) + " at " + (p ? p->chunk : std::string("?")) + ":" + std::to_string(loop->line);
  if (p && !p->name.empty()) c.name += " in " + p->name;
  if (version > 1) c.name += " (version " + std::to_string(version) + ")";
  if (p) {
    c.chunk = p->chunk;
    c.function = p->name;
  }
  c.code_bytes = bytes;
  c.insn_starts = g.a.starts;
  for (const Code::PcLine& pl : g.a.lines)
    if (pl.pc < bytes) c.pc_lines.push_back(pl);
}

}  // namespace
#endif  // NFCAST_JIT_X64

#if NFCAST_JIT_X64
// perf support (docs/notes/ast.md, "JIT", "perf"). NFCAST_JIT_PERF names what the JIT tells perf about each loop it maps:
//  - "map" (or "1"): a line "START SIZE NAME" in /tmp/perf-<pid>.map, the file perf report reads to name addresses outside every
//    mapped file. Samples in the code are then counted per loop, but perf cannot annotate them: it does not have the bytes.
//  - "dump": a record in jit-<pid>.dump (in NFCAST_JIT_PERF_DIR, default /tmp), perf's jitdump format with the code bytes, which
//    `perf inject --jit` turns into one ELF file per loop, so that perf report and perf annotate show the samples per instruction. The
//    file is mapped once with PROT_EXEC, which is how perf record learns its name (it must run with `-k mono`: the records carry
//    CLOCK_MONOTONIC times, which perf matches with its samples).
// Anything else, or unset: nothing is written. A loop's code is never unmapped while its function lives; when it is, the map has no
// way to say so (a later loop at the same address is listed again, and perf takes the last line), and the dump goes by the times.
namespace {

std::mutex perf_mu;
int perf_mode = -1;  // -1 not read yet, 0 off, 1 map, 2 dump
std::FILE* perf_map = nullptr;
int perf_dump_fd = -1;
std::uint64_t perf_index = 0;

std::uint64_t perf_now() {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<std::uint64_t>(ts.tv_sec) * 1000000000u + static_cast<std::uint64_t>(ts.tv_nsec);
}

bool perf_write(const void* p, std::size_t n) {
  const char* c = static_cast<const char*>(p);
  while (n > 0) {
    ssize_t w = write(perf_dump_fd, c, n);
    if (w <= 0) return false;
    c += w;
    n -= static_cast<std::size_t>(w);
  }
  return true;
}

// Opens the file of the mode on first use. Called with perf_mu held.
void perf_open() {
  const char* e = std::getenv("NFCAST_JIT_PERF");
  perf_mode = 0;
  if (!e) return;
  std::string v(e);
  if (v == "map" || v == "1") {
    char path[64];
    std::snprintf(path, sizeof path, "/tmp/perf-%d.map", static_cast<int>(getpid()));
    perf_map = std::fopen(path, "a");
    if (perf_map) perf_mode = 1;
  } else if (v == "dump") {
    const char* dir = std::getenv("NFCAST_JIT_PERF_DIR");
    std::string path = std::string(dir && *dir ? dir : "/tmp") + "/jit-" + std::to_string(getpid()) + ".dump";
    perf_dump_fd = open(path.c_str(), O_CREAT | O_TRUNC | O_RDWR | O_CLOEXEC, 0644);
    if (perf_dump_fd < 0) return;
    // The marker perf record looks for: a mapping of the file with execute permission. It is kept for the life of the process.
    long page = sysconf(_SC_PAGESIZE);
    if (page <= 0) page = 4096;
    if (mmap(nullptr, static_cast<std::size_t>(page), PROT_READ | PROT_EXEC, MAP_PRIVATE, perf_dump_fd, 0) == MAP_FAILED) {
      close(perf_dump_fd);
      perf_dump_fd = -1;
      return;
    }
    struct {
      std::uint32_t magic, version, total_size, elf_mach, pad1, pid;
      std::uint64_t timestamp, flags;
    } h = {0x4A695444u, 1, 40, 62 /* EM_X86_64 */, 0, static_cast<std::uint32_t>(getpid()), perf_now(), 0};
    static_assert(sizeof h == 40, "jitdump header");
    if (!perf_write(&h, sizeof h)) {
      close(perf_dump_fd);
      perf_dump_fd = -1;
      return;
    }
    perf_mode = 2;
  }
}

}  // namespace

// Tells perf about the code of LOOP, now mapped at CODE.mem (BYTES long), under NAME; FILE is its chunk, the file name of the lines.
static void perf_note(const Code& code, std::size_t bytes, const std::string& name, const std::string& file) {
  std::lock_guard<std::mutex> lock(perf_mu);
  if (perf_mode < 0) perf_open();
  if (perf_mode == 1) {
    std::fprintf(perf_map, "%llx %zx %s\n", static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(code.mem)), bytes,
                 name.c_str());
    std::fflush(perf_map);
  } else if (perf_mode == 2) {
    std::uint64_t addr = reinterpret_cast<std::uintptr_t>(code.mem);
    // JIT_CODE_DEBUG_INFO (id 2), before the load it describes (perf inject attaches it to the next load at that address): the record
    // header, code_addr, nr_entry, then per entry the address, the line, a discriminator (0) and the file name with its NUL. One entry
    // per run of bytes with one Lua line (Code::pc_lines, the same table the sampler names lines by), so `perf annotate` shows the
    // Lua line of each instruction. Entries without a line (0) are left out.
    {
      std::size_t n = 0;
      for (const Code::PcLine& pl : code.pc_lines)
        if (pl.line > 0) ++n;
      if (n > 0) {
        struct {
          std::uint32_t id, total_size;
          std::uint64_t timestamp, code_addr, nr_entry;
        } d = {2, 0, perf_now(), addr, n};
        static_assert(sizeof d == 32, "jitdump debug info record");
        std::size_t entry = 8 + 4 + 4 + file.size() + 1;
        d.total_size = static_cast<std::uint32_t>(sizeof d + n * entry);
        perf_write(&d, sizeof d);
        for (const Code::PcLine& pl : code.pc_lines) {
          if (pl.line <= 0) continue;
          struct {
            std::uint64_t addr;
            std::uint32_t line, discrim;
          } e = {addr + pl.pc, static_cast<std::uint32_t>(pl.line), 0};
          static_assert(sizeof e == 16, "jitdump debug entry");
          perf_write(&e, sizeof e);
          perf_write(file.c_str(), file.size() + 1);
        }
      }
    }
    // JIT_CODE_LOAD (id 0): the record header, pid, tid, vma, code_addr, code_size, code_index, the name with its NUL, the bytes.
    struct {
      std::uint32_t id, total_size;
      std::uint64_t timestamp;
      std::uint32_t pid, tid;
      std::uint64_t vma, code_addr, code_size, code_index;
    } r = {0, 0, perf_now(), static_cast<std::uint32_t>(getpid()), static_cast<std::uint32_t>(syscall(SYS_gettid)), addr, addr,
           bytes, perf_index++};
    static_assert(sizeof r == 56, "jitdump code load record");
    r.total_size = static_cast<std::uint32_t>(sizeof r + name.size() + 1 + bytes);
    perf_write(&r, sizeof r);
    perf_write(name.c_str(), name.size() + 1);
    perf_write(code.mem, bytes);
  }
}
#endif

std::unique_ptr<Code> compile(Node* loop, int kind, const Frame& f, std::string& why, std::int64_t tierup, int version) {
#if NFCAST_JIT_X64
  if (!value_layout_ok()) {
    why = "the layout of a value is not the one the JIT reads (a tag byte, then the payload at 8)";
    return nullptr;
  }
  // Register allocation: the first pass generates the loop with every word in memory and counts the references to each word (weighted
  // by loop depth, so the control variables, referenced on every iteration, rank first). The four most referenced words get R12-R15
  // (callee-saved) and the second pass generates the code with them. The allocation does not change what is in the subset, so the
  // second pass accepts the loop when the first did.
  const int kFirstAllocReg = 12, kAllocRegs = 4;  // R12..R15
  Gen g1;
  g1.fr = &f;
  g1.tierup = tierup;
  g1.grow_ok = !count::enabled();
  g1.stress = f.S->gc_stress;
  Code c1;
  c1.kind = kind;
  if (!top_level(g1, loop, kind, c1) || !g1.a.finish()) {
    why = g1.ok ? "internal: an unbound label" : g1.why;
    return nullptr;
  }
  std::vector<long> refs = g1.a.refs();
  refs.resize(static_cast<std::size_t>(g1.nregs), 0);
  std::vector<int> order(static_cast<std::size_t>(g1.nregs));
  for (std::size_t k = 0; k < order.size(); ++k) order[k] = static_cast<int>(k);
  std::stable_sort(order.begin(), order.end(), [&refs](int x, int y) { return refs[static_cast<std::size_t>(x)] > refs[static_cast<std::size_t>(y)]; });
  std::vector<int> phys(static_cast<std::size_t>(g1.nregs), -1);
  int next = 0;
  for (int k : order) {
    if (next == kAllocRegs || refs[static_cast<std::size_t>(k)] == 0) break;
    phys[static_cast<std::size_t>(k)] = kFirstAllocReg + next++;
  }

  // The second pass leaves out the reloads across the labels no jump of the first lands on (Asm::load); in the unexpected case that one
  // of them is a target in the second pass, it is generated once more without crossing any label.
  std::vector<bool> targets = g1.a.targets();
  std::unique_ptr<Gen> gp;
  std::unique_ptr<Code> code;
  for (int attempt = 0; attempt < 2; ++attempt) {
    gp.reset(new Gen());
    gp->fr = &f;
    gp->tierup = tierup;
    gp->grow_ok = g1.grow_ok;
    gp->stress = g1.stress;
    gp->a.set_phys(phys);
    if (attempt == 0) gp->a.set_targets(targets);
    code.reset(new Code());
    code->kind = kind;
    if (!top_level(*gp, loop, kind, *code) || !gp->a.finish()) {
      why = gp->ok ? "internal: an unbound label" : gp->why;
      return nullptr;
    }
    if (gp->a.reloads_ok()) break;
    if (attempt == 1) {
      why = "internal: a reload left out across a label that is jumped to";
      return nullptr;
    }
  }
  Gen& g = *gp;
  for (std::size_t k = 0; k < g.in_slots.size(); ++k) {
    code->in_slots.push_back(g.in_slots[k]);
    code->in_regs.push_back(g.in_regs[k]);
    if (g.written.count(g.in_slots[k]) && !g.tab[static_cast<std::size_t>(g.in_regs[k])]) {  // (a table: the frame holds it already)
      code->out_slots.push_back(g.in_slots[k]);
      code->out_regs.push_back(g.in_regs[k]);
    }
  }
  code->nregs = g.nregs;
  code->ctx_reg = g.ctx_word;
  code->traps = g.traps;
  code->base_reg = g.base_word;
  code->tmp_root = g.tmp_root;
  code->math_guards = g.math_guards;
  code->native_ops = g.native_ops;
  code->tierup_word = g.tierup_word;
  code->gc_word = g.gc_word;
  code->peeks = g.peeks;
  code->loop = loop;
  code->tierup_arg = tierup;
  code->reg_float = g.flt;
  code->reg_tab = g.tab;
  code->sites = g.sites;
  for (Code::Site& s : code->sites) {  // the live-ins are written back at every site, whether they were seen before it or not
    for (std::size_t k = 0; k < g.in_slots.size(); ++k) {
      if (g.tab[static_cast<std::size_t>(g.in_regs[k])]) continue;  // a table: the frame holds it
      if (std::find(s.bail_slots.begin(), s.bail_slots.end(), g.in_slots[k]) != s.bail_slots.end()) continue;
      s.bail_slots.push_back(g.in_slots[k]);
      s.bail_regs.push_back(g.in_regs[k]);
    }
  }
  long page = sysconf(_SC_PAGESIZE);
  if (page <= 0) page = 4096;
  // Counting (count::enabled): the code laid out again with its counters, which follow it in the mapping and stay writable.
  Counted cn;
  bool counted = count::enabled();
  if (counted) add_counters(g.a, static_cast<std::size_t>(page), cn);
  const std::vector<std::uint8_t>& text = counted ? cn.b : g.a.b;
  std::size_t bytes = text.size();
  std::size_t size = (bytes + static_cast<std::size_t>(page) - 1) / static_cast<std::size_t>(page) * static_cast<std::size_t>(page);
  std::size_t text_size = size;
  if (counted) size = cn.counters_at + (8 * cn.nseg + static_cast<std::size_t>(page) - 1) / static_cast<std::size_t>(page) * static_cast<std::size_t>(page);
  void* mem = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (mem == MAP_FAILED) {
    why = "mmap failed";
    return nullptr;
  }
  std::memcpy(mem, text.data(), bytes);
  if (mprotect(mem, text_size, PROT_READ | PROT_EXEC) != 0) {
    munmap(mem, size);
    why = "mprotect (read and execute) failed";
    return nullptr;
  }
  code->mem = mem;
  code->size = size;
  code->fn = reinterpret_cast<int (*)(std::int64_t*, int)>(reinterpret_cast<std::uintptr_t>(mem));
  describe(*code, g, loop, kind, f, bytes, version);
  if (counted) {
    code->insn_starts = cn.starts;
    code->pc_lines = cn.lines;
    code->counts = reinterpret_cast<std::uint64_t*>(static_cast<char*>(mem) + cn.counters_at);
    code->nseg = cn.nseg;
    code->count_insns = cn.insns;
    code->count_calls = cn.calls;
    code->count_flag_safe = cn.flag_safe;
  }
  {
    static const char* const kinds[] = {"while", "repeat", "for", "for"};
    code->symbol = "nfcast_jit:" + (f.cl && f.cl->proto ? f.cl->proto->chunk : std::string("?")) + ":" +
                   std::to_string(loop->line) + ":" + (kind >= 0 && kind < 4 ? kinds[kind] : "loop");
    perf_note(*code, bytes, code->symbol, f.cl && f.cl->proto ? f.cl->proto->chunk : std::string("?"));
  }
  prof_register(*code);  // a no-op unless the profiler is on (nfcast_jitprof.hpp)
  if (counted) count_register(*code);
  return code;
#else
  (void)loop;
  (void)kind;
  (void)f;
  (void)tierup;
  (void)version;
  why = "the JIT is not available on this host (it is written for x86-64 Linux)";
  return nullptr;
#endif
}

}  // namespace jit
}  // namespace nfcast
