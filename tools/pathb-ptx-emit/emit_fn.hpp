// One function of the module: class Fn of scripts/pathb-ptx-emit.rb (the header and parameters, the statements, the calls
// to the module's functions, printf, the function's text). It is a FnCtx, so the expression lowering (arith, memory,
// call, asm) is the same code the --eval-arith differentials check.
#pragma once

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "ir.hpp"
#include "lower_arith.hpp"
#include "lower_types.hpp"

// The size and alignment of a struct or union passed or returned by value: its (abi-type) form of the module.
struct AggShape {
  long long size = 0;
  long long align = 1;
  bool empty = false;  // (empty): no data, so it is not passed at all (no PTX parameter or result), as nvcc does
};

// The module's (abi-type NAME SIZE ALIGN SHAPE) forms by name (the shape is not needed: the value is copied by bytes).
// Throws BadIR when a form is malformed.
std::map<std::string, AggShape> abi_shapes(const std::vector<Node> &forms);

// What the uses of an alias do (Fn::scan_aliases): the fields it reaches (offset and PTX type => type), the pointer slots
// that hold it, and whether every use is one the pass takes (ok).
struct AliasFields {
  bool ok = true;
  std::map<std::pair<long long, std::string>, Ty> fields;
  std::set<std::string> carriers;
  // The (offset, width) of the words a copy moves (see Fn::copy_words): each needs a field of that width
  std::set<std::pair<long long, long long>> word_offs;
  // The (offset, width) of the integer zero stores (an aggregate initializer's zero fill, eight bytes at a time): they
  // set the fields inside the range to zero, and a field that crosses the range's edge keeps the struct in memory
  std::set<std::pair<long long, long long>> zero_ranges;
  // The 2-byte integer fields (offset => type): each is a field of its own, or the low or high half of a 4-byte word
  // register when one covers it (a half2 read whole by a copy and by halves by its operators)
  std::map<long long, Ty> halves;
};

class Fn : public FnCtx {
 public:
  // name is the function's IR name; index is its position among the module's functions (the frame's name,
  // __local_depot<index>); load parses the function's form. The form is parsed when the function is set up (by its own
  // compile, or by a call to it from a function being compiled) and kept until release().
  using Loader = std::function<std::unique_ptr<Node>()>;
  Fn(std::string name, size_t index, Loader load);

  const std::string &name() const { return name_; }
  // Drops the form and the body once the function is compiled and its text is taken: neither is needed again.
  void release();

  bool kernel = true;                  // an entry point (the module's kernels), else a .func
  bool recursive = false;              // a .func in a call cycle: never inlined, and declared ahead of the functions
  std::vector<Ty> params;              // the IR types of the parameters, in order
  std::optional<Ty> ret;               // the return type, nullopt for void
  bool uses_dynshared = false;         // the dynamic shared symbol is used (the module declares it)
  bool uses_printf = false;            // vprintf is called (the module declares it)
  const std::map<std::string, Fn *> *module_fns = nullptr;  // the module's functions by name (the calls)
  // The module's aggregates by name (its (abi-type) forms): the shapes of the struct and union parameters and results.
  const std::map<std::string, AggShape> *aggs = nullptr;
  // Per parameter: the shape of a struct or union passed by value (the byval parameters), set for the hidden result too.
  std::vector<std::optional<AggShape>> agg_params;
  // Per parameter: marked (noalias-ro) in the IR (a `const T *__restrict__`): a kernel's is read with ld.global.nc.
  std::vector<bool> ro_params;
  // The shape of the struct the function returns through its hidden result (sret), which is its first parameter: the
  // result is a .param array of the device function (nvcc's func_retval0), set when the function returns a struct.
  std::optional<AggShape> sret;

  // The header: the return type, the parameters and the frame slots. Idempotent.
  void setup();
  // The body, after the prologue: the registers of the parameters and the statements. It changes this function's own
  // state (its frame grows with the bodies it inlines, its slot maps are swapped while an inlined body compiles), so
  // the module compiles a copy of each set-up function (emit_module.cpp): what a caller reads of a callee (its
  // parameters, slots and frame as setup left them) then stays as it was, whichever function compiles first and in
  // whichever thread.
  void compile();
  // The function's PTX text (the .entry or .func, with its declarations and body).
  std::string text() const;
  // The declaration of a .func (its header and `;`), for a call that comes before the body: recursion.
  std::string prototype() const;

 private:
  void stmt(const Node &s);
  void rval(const Node &x, const std::string &dest, const Ty &dty);
  void call_value(const Node &x, const std::string &dest, const Ty &ty);
  void call_site(const Node &x, const std::string &dest, const Ty *ty);
  // --inline=device: whether the callee's body is compiled at its calls (not a kernel, no struct or bool parameter, no
  // printf in its body).
  bool inline_ok(const Fn *callee) const;
  // Whether a call of callee stays a call because the callee is big and this function calls it more than once.
  bool keep_big_call(const Fn *callee) const;
  mutable std::map<const Fn *, bool> big_call_;  // keep_big_call's answers
  // Whether callee inlines past the depth limit: a small function (--inline-small, g_inline_small).
  bool small_callee(const Fn *callee) const;
  mutable std::map<const Fn *, bool> small_call_;  // small_callee's answers
  // Whether x writes memory only through the function's own slots, directly or in the module functions it calls (to a
  // depth). body_writes_only_slots: the same for a whole function body.
  bool writes_only_slots(const Node &x, int depth) const;
  bool body_writes_only_slots(const Fn *f, int depth) const;
  // The .entry or .func line and its parameter list, up to the closing parenthesis.
  std::vector<std::string> header() const;
  // The body of the callee at the call x, with this function's state for its own registers, slots and labels; its
  // returns write dest (the call's register, or "" for a statement) and branch to the end of the inlined body.
  void inline_call(Fn *callee, const Node &x, const std::string &dest);
  void printf_call(const Node &x, const std::string &dest, const Ty &ty);
  AggShape aggregate(const Node &t) const;
  long long alloc_frame(long long size, long long align);
  int alloc_slot(const std::string &name) override;
  // The frame offsets of the slots of the callees inlined in this function, placed at their first use (alloc_slot): the
  // later calls of a callee use the same ones (inline_call's one region per callee)
  std::map<const Fn *, std::map<std::string, int>> inline_slot_off_;
  const Fn *inline_callee_ = nullptr;  // the callee whose body is being compiled (inline_call), null for this function's
  std::string param_name(size_t k) const;
  // Whether parameter k is a PTX .param of the function: not the sret result and not an empty object.
  bool is_ptx_param(size_t k) const;
  void emit_return();
  void scalar_u32(const std::string &name, const Node &x, const std::string &dest, const Ty &ty);
  void float_builtin(const std::string &name, const Node &x, const std::string &dest, const Ty &ty);
  void float_to_int_builtin(const std::string &name, const Node &x, const std::string &dest, const Ty &ty);
bool set_target(const std::string &atom);
  // the range and the sum a let's value is known as (ub_regs, add_regs), for the element addresses (lower_mem's index)
  void value_facts(const Node &rv, const std::string &dest, const Ty &ty);
  std::string value_key(const Node &rv);
  // (if C (then LET... (set T X)) (else LET... (set T Y))) whose lets only compute: both arms are computed and T is chosen
  bool choice(const Node &cond, const std::string &pred, const Node *then_f, const Node *else_f);
  std::string choice_key(const Node &x);   // names the value of an operand: equal keys are equal values
  std::map<std::string, std::string> slot_let_;             // a let of a slot's load, since the last statement that is no let => slot
  struct Compared { std::string op, ty, a, b; };
  std::map<std::string, Compared> compared_;                // the comparisons since then
std::map<const void *, std::pair<size_t, std::set<std::string>>> set_targets_;  // body => (its size, set targets)
  void half_convert(const std::string &name, const Node &x, const std::string &dest, const Ty &ty);
  void half_builtin(const std::string &name, const Node &x, const std::string &dest, const Ty &ty);
  void half2_builtin(const std::string &name, const Node &x, const std::string &dest, const Ty &ty);
  void half2_lanes(const std::string &name, const Node &x, const std::string &dest, const Ty &ty);
  std::string ret_bits(const Ty &t) const;
  void label(const std::string &l);
  std::string named_label(const std::string &name);

  Loader load_;
  // Shared, so that a copy compiles from the form its original set up (emit_module.cpp's workers): the copy's statements
  // point into it, and the original keeps it for the callers that inline the function.
  std::shared_ptr<Node> form_;
  size_t index_;
  std::string name_;
  bool setup_done_ = false;
  long long frame_ = 0;                // the frame's size in bytes (the slots, the printf buffers)
  long long frame_align_ = 8;          // the frame's alignment (the largest slot alignment, at least 8)
  bool sp_set_ = false;                // the frame pointer is set up (compile): the frame is declared even when it is empty
  std::map<std::string, Ty> slot_types_;  // slot name => its type (the slot form's TYPE)
  std::map<std::string, long long> slot_sizes_;  // slot name => its size in bytes
  std::map<std::string, long long> slot_aligns_;  // slot name => its alignment (the frame keeps the offset aligned to it)
  std::vector<long long> agg_off_;     // per parameter: the frame offset of its byval copy (or of the sret object)
  int ncall_ = 0;                      // the calls of module functions (their parameter names)
  std::vector<const Node *> body_;     // the statements (the forms that are not the header)
  std::vector<std::string> prologue_;  // the frame address, the parameter loads
  // [continue label (empty for a switch), break label] of the enclosing loops and switches, innermost last
  std::vector<std::pair<std::string, std::string>> loops_;
  std::map<std::string, std::string> named_labels_;  // the IR labels => their PTX labels
  std::map<const Fn *, int> inline_base_;  // the callee => its frame region in this function (inline_call shares it)
  int inline_depth_ = 0;                             // the inlined bodies being compiled (their calls inline too, to a depth)
  std::string inline_dest_;                          // the register of the inlined call's value ("" for a statement)
  std::string inline_end_;                           // the label after the inlined body
  std::optional<Ty> inline_ret_;                     // the inlined function's return type
  // The registers whose value is the address of a function of the module ((let %N T (bitcast T &"f"))): the
  // constructor argument of __cxa_vec_ctor, which is called directly (the emitter has no indirect calls).
  std::map<std::string, std::string> fn_values_;
  void vec_ctor(const Node &x);
  // --promote=slots: the slots of body (with their types) that live in registers, and their registers in promoted.
  void promote_slots(const std::vector<const Node *> &body, const std::map<std::string, Ty> &types);
  // --unroll=loops: the loop after the init store `store T $name START` is compiled once per iteration when its trip
  // count is a constant (the shape the front end gives a for loop). False, with nothing emitted, when it is not.
  // (copy N DST SRC) where one side is an alias token: the words move between field registers and memory.
  void copy_words(long long n, const Node &dst, const Node &src, long long typed);
  bool unroll_loop(const Node &init, const Node &loop);
  bool unroll_next_ = false;  // the statement that follows a __nfcxx_unroll() marker (--unroll=loops)
  // A kernel's __launch_bounds__ (the rewriter's __nfcxx_launch_bounds(N, M) call at the start of its body): the entry's
  // .maxntid N and, when M > 0, .minnctapersm M. 0: none.
  long long maxntid_ = 0, minctas_ = 0;
  // The straight-line region being compiled (a branch of an if, a loop body, a switch arm, the code after a label), and
  // the region each IR register's let was compiled in: a set of a register to a struct slot in registers makes the
  // register an alias token, which is right only where the set and the let are in one region (scan_aliases' rule).
  int branch_id_ = 0, branch_seq_ = 0;
  std::map<std::string, int> let_branch_;
  // The integer constant a set put in a register (a ?: merge whose if folded: flash attention's k0_stop), and the region
  // of the set: known_int takes it only in that region (scan_aliases' set_const, the same rule). A let forgets it.
  std::map<std::string, std::pair<long long, int>> set_consts_;
  // Store-to-load forwarding of integer constants through the slots whose address is not taken (FnCtx::slot_consts):
  // forward_store records or forgets what a store puts in its slot; known_int is an operand's constant (a literal, or a
  // register known constant that no set changes).
  void forward_store(const Node &s);
  bool stmt_taken_path(const Node &s);
  bool known_int(const Node &o, long long &k);
  bool slot_taken(const std::string &slot);
  // The state space a pointer register of the body points into: 'S' shared, 'G' global, 'R' global and read-only (a
  // kernel's (noalias-ro) parameter), or 0 when it is not known (see
  // Fn::addr_space in emit_fn.cpp). A load or store through a register of a known space names it (FnCtx::space_of).
  char addr_space(const std::string &atom);
  bool addr_nonnull(const std::string &atom);
  // Drops the null checks (setp.eq.u64 P, R, 0; @P trap;) of the registers that every definition in the function's text
  // makes a frame or module address (or a constant offset or copy of one): the IR's (nonnull) of a slot's address that
  // reached the check through a struct's field registers (a lambda's by-reference captures), where addr_nonnull cannot
  // follow it.
  void forward_halves();
  void drop_frame_null_checks();
  // Merges the traps of the checks (@P trap;) in each run of lines without side effects: the first P starts the run's
  // condition, each later one is or-ed into it, and one @C trap; comes before the line that ends the run (a store, an
  // atomic, a call, a branch, a label, a barrier, a scope brace, or any instruction not known to be free of effects).
  // A failing check still traps before anything is written; only loads and arithmetic may run first.
  void merge_check_traps();
  // the frame when nothing reads it: its pointer only feeds dead address computations (the slots of an inlined helper
  // whose accesses all became registers): those lines and the depot go (ptxas drops the dead adds but keeps the frame)
  void stop_threads();
  void drop_dead_frame();
  void addr_facts();  // computes addr_spaces_ and addr_nonnull_ for the body
  std::unordered_map<std::string, char> addr_nonnull_;
  // pointer register or slot => the kernel pointer parameter ("%K"), or the let of a pointer field of a byval parameter,
  // that every definition of it is an offset, element address or cast of ("" while unknown, "X" for none): its (nonnull)
  // tests that root (Fn::null_root)
  std::unordered_map<std::string, std::string> null_root_;
  std::string null_root(const std::string &atom);
  // --check-hoist: the null checks of a loop's body that test a root (null_root) and run on every trip before anything
  // leaves the body's straight code are tested once before the loop, guarded by the loop's entry test (hoist_loop_checks
  // emits that test and the trap, and returns the checks, which stmt then leaves out of the body while it compiles it)
  std::unordered_multiset<const Node *> hoisted_checks_;
  std::vector<const Node *> hoist_loop_checks(const Node &body);
  // the lets of the function's top level before its first label: their registers hold their values wherever later code
  // runs (a root's register that a loop's preheader may test)
  std::optional<std::unordered_set<std::string>> top_lets_;
  std::map<std::string, char> param_nonnull_;  // an inlined callee's parameters: 'N' when the argument is never null
  std::map<std::string, std::string> param_roots_;   // ... and the root of each pointer argument (Fn::null_root)
  std::set<std::string> nonnull_regs;          // the PTX registers of the lets addr_nonnull says are never null
  // The spaces of the body being compiled (computed at its first question; inline_call sets them aside for a callee's),
  // and the spaces of its parameters (a callee's: those of the arguments of the call it is inlined at).
  std::optional<std::unordered_map<std::string, char>> addr_spaces_;
  std::map<std::string, char> param_spaces_;
  // The shared-state address (32 bits) of a value addr_space says is shared: its register's twin (FnCtx::shared_twin),
  // or else its generic address converted.
  std::string shared_twin_of(const Node &v);
  // The register that holds the shared-state address of a shared set target ("%N") or pointer slot ("$name") of the body:
  // each set or store writes it beside the value, so a later read of the register or the slot has it.
  std::string stable_twin(const std::string &key);
  std::map<std::string, std::string> stable_twins_;
  std::map<const void *, std::pair<size_t, std::unordered_set<std::string>>> taken_slots_;  // body => (its size, taken slots)
  // --struct-slots: the struct slots of this function whose fields live in registers (sra_slots, sra_fields), and the
  // pointer slots that carry their addresses (carrier_slots).
  void plan_struct_slots();
  // The uses of the aliases (the slots of seed_slots, or the registers of seed_regs, at offset 0) in body: the fields
  // they reach, the pointer slots they are stored in, and ok when every use is one of the forms the pass takes.
  // facts: the body's registers that a set changes and its slots whose address is taken, when the caller has them (a
  // scan of each candidate slot of one body); null computes them.
  struct BodyFacts {
    std::unordered_set<std::string> set_targets, taken, named;  // named: every slot the body mentions
  };
  static BodyFacts body_facts(const std::vector<const Node *> &body);
  void scan_aliases(const std::vector<const Node *> &body, const std::set<std::string> &seed_slots,
                    const std::set<std::string> &seed_regs, int depth, AliasFields &out,
                    const BodyFacts *facts = nullptr) const;
  // The body of a function's form (its statements, without the header), read from f's form or a fresh load into holder.
  std::vector<const Node *> body_forms(const Fn *f, std::unique_ptr<Node> &holder) const;
};
