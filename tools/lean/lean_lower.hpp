// The LCNF dump reader and the LCNF-to-Path-B lowering (see docs/notes/lean-pathb.md).
// Contract mirrors tools/cpython/cpy_lower.hpp: load_lcnf parses, lower_module lowers,
// refuse() throws "refused: <reason>" (exit 3); anything else is a hard error (exit 1).
//
// Dump format (written by lean/LeanPathB/Export.lean, one S-expr per line):
//   (lcnf TOOLCHAIN)
//   (fun NAME (params P...) (locals N) [(unboxed)]
//     (const C VAL) ...          small-Nat/bool/unit constants bound to slot C
//     (add DST A B)              DST = A + B, small-Nat inline, GMP fallback via leanrt_nat_add
//     (sub|mul|div|mod DST A B)  same shape as add (Nat div/mod panic on zero, sub saturates)
//     (eq|lt DST A B)            DST = (A==B)/(A<B) as 0/1 small-Nat, inline + leanrt_nat_cmp fallback
//     (call DST F A...)          DST = leanf_F(params A...); F is a module function index
//     (pap DST F ARITY CAP...)   DST = closure of F capturing CAPs (ARITY = F params)
//     (apply DST FN ARG...)      DST = apply closure FN to ARGs (via leanf_apply)
//     (extern DST NAME ARG...)   DST = NAME(DST, ARGS...) direct runtime helper call
//     (world DST)                DST = the World token (for IO actions)
//     (tagof DST SRC)            DST = small-Nat tag of SRC (for casing runtime sums)
//     (ctor DST TAG F...)          DST = heap object {tag, fields...} (TAG = ctor index)
//     (proj DST SRC I)         DST = field I of heap object SRC (0-based; incs the field)
//     (ctag DST SRC)           DST = small-Nat ctor index of heap object SRC
//     (str DST "TEXT")         DST = heap String (C-escaped bytes via module table)
//     (copy DST SRC)           DST = SRC as an owned reference (struct copy + inc)
//     (inc S) / (dec S)        explicit RC ops: share / release slot S
//     (if C (then T...) [(else E...)])   if slot C != 0 run T ops else E ops
//     (switch V (case K OPS...)... [(default OPS...)])  C fallthrough arms
//     (loop (body B...) (step S...))     with (break)/(continue)
//     (goto L) (label L)         join points (jp target first, then fall-through)
//     (return C)                 copy slot C to %0 (the ret out-param), return
//     )
// Operands A/B/C are local slot indices. Anything else is refused with a named reason.
// `(unboxed)`: all params and the result are small-Nat. The lowering emits a second,
// unboxed version leanf_K_ub operating on raw longs (no LO boxing): overflow bails
// out (returns 0) to the boxed version, so it never miscompiles. Call sites whose
// args are provably small call the unboxed version first (callu selection is inferred,
// never trusted from the dump).
#ifndef NFCXX_LEAN_LEAN_LOWER_HPP
#define NFCXX_LEAN_LEAN_LOWER_HPP

#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace lean {

// One LCNF-level operation inside a Fun body.
struct Op {
  enum class Kind { Const, Add, Sub, Mul, Div, Mod, Call, Return, Eq, Lt, If, Switch, Loop, Goto, Label, Break, Continue, Unreachable, Pap, Apply, Extern, World, Tagof, Ctor, Proj, Ctag, Copy, Inc, Dec, Str } kind = Kind::Const;
  long dst = 0;              // Const/Add/Sub/Mul/Div/Mod/Call/Eq/Lt: destination slot
  long a = 0, b = 0;         // Add/Sub/Mul/Div/Mod/Eq/Lt: operand slots; Call: callee index in a
  std::vector<long> args;    // Call: argument slots
  std::string ext;           // Extern: the runtime helper name
  std::string str;           // Str: the decoded literal bytes
  long value = 0;            // Const: the small integer value
  int value_kind = 1;        // Const: LO tag (1 small-Nat, 2 bool, 3 unit)
  // If: cond slot in a; then/else op lists. Switch: scrutinee in a; cases.
  // Loop: body/step op lists. Goto/Label: label id in a.
  std::vector<Op> then_ops, else_ops;
  std::vector<std::pair<long, std::vector<Op>>> cases;  // (const value, ops)
  std::vector<Op> default_ops, body_ops, step_ops;
};

// A decoded LCNF compilation unit: one entry per monomorphized FunDecl (mirrors cpy::Code).
struct Fun {
  std::string name;
  std::vector<std::string> params;
  long nlocals = 0;
  bool unboxed = false;  // all params + result are small-Nat: emit leanf_K_ub too
  std::vector<Op> ops;
  // Labels of an inlined pure callee (and its join): reached only through scalar ops, so the deferred
  // projections of the code around it stay deferred across them (lower_fun checks every edge agrees).
  std::set<long> transparent_labels;
};

struct Lcnf {
  std::string producer;  // "lean-lcnf-<toolchain>"
  std::vector<Fun> fns;
};

Lcnf load_lcnf(const std::vector<std::uint8_t> &bytes);
std::string lower_module(const Lcnf &mod, const std::string &source_name);

[[noreturn]] void refuse(const std::string &what);

}  // namespace lean

#endif  // NFCXX_LEAN_LEAN_LOWER_HPP
