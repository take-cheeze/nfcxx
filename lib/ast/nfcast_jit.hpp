// nfcast JIT, the machine-code tier for loops (docs/notes/ast.md, "JIT"). A hot `while`, `repeat` or integer `for` loop whose body is
// arithmetic on locals, integers and floats, is encoded to x86-64 in memory and taken over at the same points as the C tier's loops
// (tier_loop in nfcast_tier.cpp). Everything else is refused at compile time and stays with the interpreter (or the C tier).
// Calls (docs/notes/ast.md, "The calls"): a call of a global, an upvalue or a local of the loop's function, as a statement or as a
// number the code uses, is made by the interpreter's own call path through a helper; the callee's error leaves the loop as the
// interpreter's does, and a result of another kind than the code expects finishes the statement in the interpreter.
// Off unless TierOptions::jit is set (the test driver takes --jit); off altogether on any host but x86-64 Linux.
// The compiled loops can be profiled by a sampling profiler built in (nfcast_jitprof.hpp, docs/notes/ast.md "JIT profile"), opt-in,
// and counted exactly, instruction by instruction (Code::counts, "JIT counts"), opt-in too.
#pragma once
#include <cstddef>
#include <climits>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "nfcast_tier.hpp"

namespace nfcast {

struct Frame;

namespace jit {

// The JIT's view of a node (nfcast_nodes.cpp): the tier's (tier_view), and two kinds only the JIT compiles, which the tier's view
// leaves K_NONE. They are not in TierView::Kind (the C tier never sees them); the values are past its enumerators.
//   K_TABLE     a table constructor whose items are single values: kids = the values, blocks = the constant string key of each
//               item, or null for a positional one
//   K_SETFIELD  a store to a field of a table (SetFieldTab, the class such a store has settled into): kids = {object, value}, name
constexpr TierView::Kind K_TABLE = static_cast<TierView::Kind>(60);
constexpr TierView::Kind K_SETFIELD = static_cast<TierView::Kind>(61);
//   K_COLD      a table element or field access (a read or a store) whose node has not settled: it has not run yet (a branch the
//               loop has not taken), or is still recording its operands. The code leaves at it (Code::traps)
constexpr TierView::Kind K_COLD = static_cast<TierView::Kind>(62);
}  // namespace jit
void jit_view(Node* n, TierView& v);
// The table of the constructor CTOR (a K_TABLE node) with the values of its items given, built as the interpreter builds it.
Table* jit_table_build(State& S, Node* ctor, const Value* vals);
namespace jit {

// True on x86-64 Linux, the hosts the encoder is written for. Elsewhere compile() refuses every loop with a reason saying so.
bool available();

// The machine code of one loop, with what its entry needs and what its end gives back.
struct Code {
  Code() = default;
  Code(const Code&) = delete;
  Code& operator=(const Code&) = delete;
  ~Code();
  void* mem = nullptr;       // the mapped code (read and execute, never writable at the same time)
  std::size_t size = 0;      // its length in bytes, a whole number of pages
  // Runs the loop on REGS (one 64-bit word per register, filled by run()) from ENTRY: 0 is the top of the loop, k > 0 the continuation of
  // deopt site k's unit (see Site). Returns 0 when the loop ran to its end, else the number of the site it stopped at.
  int (*fn)(std::int64_t* regs, int entry) = nullptr;
  int kind = 0;              // the TierLoopState::Kind it was made for
  std::string symbol;        // "nfcast_jit:<chunk>:<line>:<while|repeat|for>": its name for perf and lib/prof (NAME is for people)
  int nregs = 0;             // registers REGS has
  std::vector<char> reg_float;  // per register: 1 when it holds a float (its IEEE double bits), 0 an integer
  std::vector<char> reg_tab;    // per register: 1 when it holds a table (its Table* word); the frame slot of a table local holds the table too, always
  // A frame slot the loop reads or assigns without declaring it is a live-in: the frame must hold a value of the type of its register
  // at entry (entry_ok: an integer, a float, or a table), and it is loaded into its register. The live-ins the loop assigns are written
  // back when it ends.
  std::vector<int> in_slots, in_regs;
  std::vector<int> out_slots, out_regs;
  int state_regs[3] = {-1, -1, -1};  // FOR_INT: the registers of the next value of the variable, the count, and the step; FOR_FLT: the
                                     // registers of the next value, the limit and the step (doubles)
  int ctx_reg = -1;       // the word that holds the address of the run's context (run() stores it; the calls use it), or -1
  // The word that holds the address of the frame's slots (Frame::base; run() stores it), or -1: the code writes a table that a local
  // of the loop takes into the local's frame slot, where the collector finds it (docs/notes/ast.md, "Tables made in the loop").
  int base_reg = -1;
  bool tmp_root = false;  // the code has a table constructor: run() gives it a root for the table made last (JitCtx::troot)
  // The word the code tests at its loop edges, or -1 when it has no safe points (a loop that cannot allocate). Not zero: a safe point
  // of the collector may be due, and the code leaves through a SAFEPOINT site. run() and the helpers that allocate set it.
  int gc_word = -1;
  // The math library functions the code runs as operations and reaches through a binding (`local floor = math.floor`): entry_ok checks
  // that the binding holds the function (native_math_op gives OP). KIND: 0 upvalue IDX of the frame's closure, 1 the global NAME, 2 the
  // local in slot IDX (in a Cell if CELL), 3 the field FIELD of the table the global NAME holds (`math.floor`).
  struct MathGuard {
    int kind = 0, idx = -1;
    bool cell = false;
    String* name = nullptr;
    int op = 0;
    String* field = nullptr;
  };
  std::vector<MathGuard> math_guards;
  // The code runs a math library function as an operation. In the interpreter that is a native call, which raises a stack overflow at
  // State::max_depth: entry_ok leaves such a frame to the interpreter.
  bool native_ops = false;
  Node* until = nullptr;  // REPEAT: its condition, evaluated by the interpreter when a call finishes an iteration (see Site, CALL)
  // Deopt (docs/notes/ast.md, "JIT"). When the code stops at an operation it cannot finish, the locals of the site are written back to
  // the frame (Site::bail_slots and bail_regs) and the code returns the site's number k (1-based). Then the interpreter runs the unit the
  // site is in on the frame (the statement or condition the operation is in), and:
  //  - RAISE: the unit raises the error of the operation (a zero divisor); the interpreter returns from it only by a bug;
  //  - STMT: the unit is a statement that completes (a table element that is read or written in the interpreter's way); the loop goes
  //    on at Site::entry, the statement after the unit;
  //  - COND: the unit is a condition; the loop goes on at Site::entry when it is true, at Site::entry_false when it is false.
  // Entries are numbered from 1 (Site::entry and entry_false are such numbers); run() re-enters the code with them.
  //  - CALL: the code stopped at a call (node) whose result was not the kind the code expected, or whose callee raised an error. The
  //    error is raised by run() once the code has left (the interpreter's own). The other kind of result finishes the statements of
  //    CHAIN in the interpreter, the call returning that value there (the statement the call is in first, then the rest of its block and
  //    of each enclosing block up to the loop's body), and the loop goes on in the interpreter from the next iteration (run() returns
  //    kRunGo, or kRunStop when the loop ended there). The loop's code is not re-entered: a statement may assign a local a value of another kind than the code has it as.
  //  - FINISH: the code stopped at an operation whose result is not of the kind the code has it as (math.floor of a float beyond the
  //    integers, a table element or a vararg of another kind than the local it goes to). Nothing of the statement the operation is in
  //    has taken effect (no call of it has run, its stores come last), so the interpreter runs CHAIN from that statement, and the loop
  //    goes on in the interpreter from the next iteration, as after a CALL.
  //  - SAFEPOINT: not a deopt. The code left at a loop edge because a safe point of the collector may be due (GC_WORD). run() runs
  //    the safe point (the locals are written back first, for the error it can raise) and the code goes on at Site::entry.
  struct LineBytes {  // guest bytes read and written on a line
    int line;
    std::uint32_t lb, sb;
  };
  struct Site {
    enum Kind { RAISE = 0, STMT = 1, COND = 2, CALL = 3, FINISH = 4, SAFEPOINT = 5 };
    Node* node = nullptr;  // RAISE, STMT, COND: the unit; CALL: the call node; FINISH: null
    int kind = RAISE;
    bool stmt = false;  // RAISE: the unit is a statement (exec), else an expression or condition (eval)
    bool cold = false;  // FINISH: the code left at a node that had not settled (Code::traps): not a bailout
    int entry = 0, entry_false = 0;
    std::vector<Node*> chain;  // CALL, FINISH: the statements the interpreter runs after the code stopped here, in order (see above)
    // The locals written back when the code stops here: every frame slot of the loop with its register, as the slot is at this point
    // of the loop (a slot the loop reuses in two blocks has one register per declaration; the live-ins are in every site). Table
    // registers are not written back: the frame holds the table.
    std::vector<int> bail_slots, bail_regs;
    // For the counters (STMT, COND): the bytes of the unit that the code had not counted when it left here, and the line they belong to.
    // The interpreter runs the unit, and run() adds these to the loop's counts (docs/notes/ast.md, "JIT counts").
    std::uint32_t redo_lb = 0, redo_sb = 0;
    int line = 0;
    // For a merged count run (count::merged): the accesses the code has made when it leaves here that the interpreter makes again
    // when it runs the unit (CALL: the statement the call is in), so that they are counted once. A line of -1 marks accesses on a
    // path that cannot be told at compile time; such a site is not compiled in a merged run.
    std::vector<LineBytes> seen;
  };
  std::vector<Site> sites;

  // ---- what the readers of the machine code get (the sampling profiler, nfcast_jitprof.hpp; docs/notes/ast.md, "JIT profile") ----
  // None of this is read by run(): it describes the code for a report. The encoder fills it as it emits; compile() copies it here.
  std::string name;              // "for loop at test:3 in main chunk": the loop's kind, chunk and line, and the function it is in
  std::string chunk, function;   // of the function the loop is in, as the interpreters' line counts name them
  std::size_t code_bytes = 0;    // the bytes of code written at MEM (SIZE is that rounded up to whole pages)
  std::vector<std::uint32_t> insn_starts;  // the offset of every instruction the encoder emitted, ascending (the code has no data)
  // The source line of the code from each offset on: PC_LINES[k] covers the bytes from its pc to the next entry's pc (the last one to
  // the end). The line is the one of the statement, condition or loop header being encoded (Node::line), so a hot instruction can be
  // named by the Lua line it does the work of; the prologue, the exits and the deopt stubs carry the loop's own line.
  struct PcLine {
    std::uint32_t pc;
    int line;
  };
  std::vector<PcLine> pc_lines;
  void* prof = nullptr;  // the profiler's record of this code while it is registered (nfcast_jitprof.cpp), else null

  // ---- exact counts (nfcast_jitprof.hpp, "count"; docs/notes/ast.md, "JIT counts") ----
  // When counting is on, compile() cuts the code into segments (straight runs entered only at their first instruction: at the entry,
  // at every jump target, after every conditional jump, jump and return) and puts a counter update before each, so that each
  // instruction of the loop ran as often as its segment's counter says. The counters are in the mapping, after the code (COUNTS, one
  // word per segment, NSEG of them). The instructions and the lines above (insn_starts, pc_lines, code_bytes) are those of the code
  // with the updates in it; COUNT_INSNS names the loop's own instructions in it (not the updates'), with their segment and line.
  std::uint64_t* counts = nullptr;
  std::uint32_t nseg = 0;
  struct CountInsn {
    std::uint32_t offset;  // in the code as mapped
    std::uint32_t seg;
    int line;
    std::uint32_t lb = 0, sb = 0;  // the bytes of table elements and globals it reads and writes each time it runs
    std::uint32_t dup_lb = 0;      // of LB, those the interpreter's helper it calls counts itself (the global a call reads)
  };
  std::vector<CountInsn> count_insns;
  struct CountCall {  // a call the code makes (`mov rax, imm64; call rax`): to the interpreter's helpers
    std::uint32_t seg;
    int line;
    std::uintptr_t callee;
    const char* callee_name;  // the helper's name (jit_pow, jit_call_helper, ...), or null
  };
  std::vector<CountCall> count_calls;
  std::uint32_t count_flag_safe = 0;  // the updates made without touching the flags (where they are live: see compile)
  void* count_rec = nullptr;          // the counting runtime's record of this code while it is registered, else null

  // ---- tier-up (docs/notes/ast.md, "JIT tier-up") ----
  // When compile() is given a threshold, the code counts the iterations of the loop it took over in word TIERUP_WORD of REGS, and at
  // the top of an iteration where the count has reached the threshold it leaves (the site kTierUpSite): run() writes the live-ins back
  // and returns kRunTierUp with ST the state of the iteration about to run, so the interpreter goes on and the tier asks the C tier for
  // the loop. TIERUP_COUNT carries the count from one run to the next (run() loads it into the word and stores it back); the tier sets
  // it back to 0 to wait another threshold, or to kTierUpNever.
  int tierup_word = -1;
  mutable std::int64_t tierup_count = 0;

  // ---- versions (docs/notes/ast.md, "Versions") ----
  // The code is made for the kinds its live-ins have (the guard) and for the kind of the elements it reads into locals, which it
  // takes from the first element of each table when it is compiled: PEEKS, per table local (SLOT; -1 for the frame's varargs) the
  // kind its elements are read as. The first Code of a loop (the one the tier holds) owns the other versions of the loop's code,
  // which entry_ok makes at an entry that none fits and chooses among (ACTIVE, which run() then runs). LOOP and TIERUP_ARG are
  // what compile() was given, to make them.
  struct Peek {
    int slot;
    bool flt;
    bool tab = false;  // the elements are read as tables (`local p = ps[i]`)
  };
  std::vector<Peek> peeks;
  Node* loop = nullptr;
  std::int64_t tierup_arg = 0;
  mutable std::vector<std::unique_ptr<Code>> versions;
  mutable const Code* active = nullptr;
  mutable int version_failures = 0;  // versions that could not be made (the loop is refused for those kinds): no more after two
  // The nodes the code leaves at because they had not settled when it was made (K_COLD; docs/notes/ast.md, "Cold code"): the
  // interpreter runs their statement, which makes them settle and replaces them. A version with a trap whose node has been replaced
  // is stale: entry_ok makes another in its place.
  std::vector<Node*> traps;
};

constexpr int kTierUpSite = 0x7FFFFFFF;  // what the code returns when it leaves for the tier-up
constexpr std::int64_t kTierUpNever = INT64_MIN;  // a count that never reaches a threshold

// The code of the loop LOOP, which is a `while`, `repeat` or numeric `for` (KIND: the TierLoopState::Kind it is entered with). The
// types of its live-ins are the types of their values in the frame F, now (the loop is compiled for them). Null with WHY set when the
// loop is not in the subset (docs/notes/ast.md, "JIT" lists it).
// TIERUP > 0: the code counts its iterations and leaves after that many (see Code::tierup_word); 0: it never does.
// VERSION: which version of the loop's code this is (see Code::versions), for its name.
std::unique_ptr<Code> compile(Node* loop, int kind, const Frame& f, std::string& why, std::int64_t tierup = 0, int version = 1);

// The entry guard: every live-in holds a value of its type (an integer, a float, or a table). Checked at every takeover; nothing runs
// unless it holds. It holds when it does for one version of the loop's code, which may be one made here for this frame
// (Code::versions); run() then runs that version.
bool entry_ok(const Frame& f, const Code& c);

// What run() returns when a call's result was not the kind the code expected, or the callee raised no error but the loop ended in the
// interpreter: the loop goes on in the interpreter from the state ST it was given and updated (kRunGo: the state of the next iteration;
// kRunStop: the loop ended there, a break or the end of a repeat). A callee's error is raised from run() by the exception.
constexpr int kRunGo = -1;
constexpr int kRunStop = -2;
// What run() returns when the iterations counted for the tier-up reached the threshold: the code left at the top of an iteration, the
// live-ins are in the frame, ST is the state of the iteration about to run, and the loop goes on in the interpreter from there (as
// kRunGo).
constexpr int kRunTierUp = -3;

// Runs the code from the state ST (the state of a FOR_INT loop at the top of an iteration, see TierLoopState) with the guard holding.
// Returns 0 when the loop ran to its end, and writes the live-ins that the loop assigns back to the frame: the interpreter goes on
// after the loop. Each deopt (see Code::Site) adds one to BAILOUTS, runs the unit of its site in the interpreter and goes on in the
// code. An error the interpreter raises in a unit (a zero divisor) leaves run() by the exception, as the interpreter's own would.
// A call that stops the code is finished by the interpreter, and run() returns kRunGo or kRunStop (see Code::Site, CALL).
int run(Frame& f, const Code& c, TierLoopState& st, std::uint64_t& bailouts);

}  // namespace jit
}  // namespace nfcast
