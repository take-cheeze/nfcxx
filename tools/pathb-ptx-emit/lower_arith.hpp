// The per-function emission state of scripts/pathb-ptx-emit.rb's class Fn (the body lines, the register and label
// counters, the IR register map, the slots) and the arithmetic, comparison and conversion lowering that runs against
// it: the Ruby's rval branches for wadd..cf2i and the lt..ne comparisons, and their helpers (checked_div,
// checked_shift, compare, int_convert, float_to_int, canon); the memory forms (lower_mem.cpp) and the @name operands
// (module_operand); and (lower_call.cpp) the device-intrinsic, warp and atomic calls and the ptx-asm statement. Phase 3
// of the port; the module-function call and printf lowering are not here yet and refuse by name.
#pragma once

#include <map>
#include <set>
#include <string>
#include <vector>

#include "ir.hpp"
#include "lower_types.hpp"
#include "module_decls.hpp"

// An operand: its PTX text (a register, or an immediate) and its IR type (the Ruby's [text, ty]).
struct Operand {
  std::string text;
  Ty ty;
};

// An IR register: its PTX register and its IR type (the Ruby's @regs values).
struct RegInfo {
  std::string ptx;
  Ty ty;
};

// --f2i=convert (the .cu device path): cf2i is the GPU's conversion, as nvcc emits it (cvt.rzi saturates, NaN gives 0
// up to 32 bits; a 1- or 2-byte target converts to 32 bits and keeps the low bytes), not the range check that traps. CUDA
// code relies on it (llama.cpp's quantize_mmq_q8_1 converts NaN for an all-zero block).
extern bool g_f2i_convert;

// --int=gpu (the .cu device path): integer division and remainder by zero, INT_MIN / -1, and shift counts of the width
// or more are what the GPU does with them, as nvcc emits them (div/rem: an unspecified value; shl/shr: the count is
// clamped to the width), not the checks that trap. CUDA code relies on it (llama.cpp's flash_attn_ext_vec computes
// `sequence % ne33` with ne33 == 0 when there is no mask, and does not use the result).
extern bool g_int_gpu;
// --fmad=on: f32 and f64 add, sub and mul without a rounding modifier, so ptxas may contract a multiply and an add into
// an fma, as nvcc does by default (-fmad=true). Off (the emitter's default), each is rounded (.rn) on its own.
extern bool g_fmad;
// --sm=N: the target's number (75 for sm_75, 120 for sm_120a), for an instruction only newer targets have
// (cvt.rn.f16x2.f32 from sm_80)
extern int g_sm_num;
// --fast-math: nvcc's -use_fast_math for f32: subnormals flushed (.ftz), division and square root approximate
// (div.approx.ftz, sqrt.approx.ftz), and the exp and log sequences flushed too. f64 is unchanged.
extern bool g_fast_math;
extern bool g_index_fold;  // --index-fold: an int index plus a constant is an address offset (emit_fn.cpp)
// --checks=off: no traps for the IR's (nonnull P) and (bounds I N) checks in device code (nvcc has none). On by default.
extern bool g_device_checks;
// --check-merge=off: each check traps where it is. On by default: within a run of instructions without side effects
// (loads, arithmetic), the checks' predicates are or-ed and one trap comes before the next store, call, branch, label or
// barrier (Fn::merge_check_traps in emit_fn.cpp), so ptxas can schedule the run's loads together.
extern bool g_check_merge;
// --check-prove=off: every check stays. On by default: a check that a range analysis of the function's registers shows
// can never fail is dropped (prove_checks in check_prove.cpp); the ranges use the thread index limits (.maxntid) and the
// facts of the __builtin_assume checks that dominate the check.
extern bool g_check_prove;
// Fn::compile's pass for --check-prove: LINES is the body, PROLOGUE the lines before it (parameter loads), MAXNTID the
// kernel's .maxntid (0: none, or not a kernel).
void prove_checks(std::vector<std::string> &lines, const std::vector<std::string> &prologue, long long maxntid);

// --inline=device (the default; --inline=off turns it off): a call of a function of the module is compiled into the caller, its body at the
// call (Fn::inline_call), as nvcc inlines the __device__ helpers of a kernel. A callee the inliner does not take (a
// struct argument, a bool, a printf, a call inside the inlined body) is still a call.
extern bool g_inline_device;

// --promote=slots (the default; --promote=off turns it off): a frame slot whose every use is a whole load or store of its
// scalar type (a 4- or 8-byte integer, a pointer, a float) lives in a register (Fn::promote_slots); the frame keeps its
// bytes, the accesses are movs.
extern bool g_promote_slots;

// --unroll=loops (the default; --unroll=off turns it off): a loop that a `#pragma unroll` marks (the rewrite's __nfcxx_unroll() call) with a constant trip count is
// compiled once per iteration, the counter a constant in each copy (Fn::unroll_loop). Opt-in until it is measured.
extern bool g_unroll_loops;

// LOCAL_TRACE=1 (attribution only, off by default): each frame load and store is marked in the PTX as a comment with the slot
// its address came from.
extern bool g_local_trace;
extern bool g_addr_space;  // --addr-space: pointers derived from shared or global objects are accessed in their state space (emit_fn.cpp)
extern bool g_nc;          // --nc: loads through a kernel's (noalias-ro) pointer parameters are ld.global.nc (needs --addr-space)

// --struct-slots (default; --struct-slots=off turns it off): a struct slot whose every use is a field access, possibly
// through the address of the slot handed to an inlined function, has a register per field (Fn::plan_struct_slots).
extern bool g_struct_slots;

// Ruby's Float#to_s (shortest round-trip digits; fixed notation for decimal exponents -3..16, else d.ddde+XX).
std::string ruby_float_s(double d);

class FnCtx {
 public:
  std::vector<std::string> lines;               // the body: each line already indented as the Ruby's emit writes it
  std::map<std::string, RegInfo> regs;          // IR register "%N" => its PTX register and type
  std::map<std::string, int> count = {{"p", 0}, {"r", 0}, {"rd", 0}, {"f", 0}, {"fd", 0}, {"h", 0}};
  int nlab = 0;
  // slot name => byte offset in the frame, or -1 until its address is first taken (alloc_slot places it then)
  std::map<std::string, int> slots;
  // The frame offset of a slot whose address is needed for the first time: a slot that lives in registers (promoted,
  // its fields scalarized) never asks, so it takes no frame bytes. The frame grows only in Fn (emit_fn.cpp).
  virtual int alloc_slot(const std::string &name) { throw BadIR("slot " + name + " has no frame offset"); }
  virtual ~FnCtx() = default;
  std::map<std::string, RegInfo> promoted;      // slot name => the register its scalar lives in (--promote=slots)
  std::map<std::string, long long> const_slots; // slot name => its value in an unrolled copy of a loop (Fn::unroll_loop)
  // slot name => (the integer constant the last store on this straight-line path put in it, the store's size): a load of
  // the same size is that constant (Fn::forward_store). Only slots whose address is not taken.
  std::map<std::string, std::pair<long long, long long>> slot_consts;
  // register => the alignment of the object a pointer register points to (its pointer type names a struct); a copy from or
  // to it can use words of that alignment
  std::map<std::string, long long> ptr_align;
  std::map<std::string, std::string> frame_origin;  // register => the frame slot its address is (LOCAL_TRACE)
  // the registers that hold a generic address of shared memory (a __shared__ object, the dynamic shared memory, and
  // offsets and casts of them): a load or store through one is ld.shared or st.shared of the converted address
  std::set<std::string> shared_regs;
  // a register of shared_regs => the register of the same address in the shared state space (32 bits), computed beside
  // it: a load or store through it is ld.shared or st.shared of that address, as nvcc's (LDS and STS with the offset in
  // the instruction, no generic address); the generic chain is left to ptxas to drop
  std::map<std::string, std::string> shared_twin;
  // the registers that hold a generic address of global memory (a kernel's pointer parameter, offsets of it; see
  // Fn::addr_space): a load or store through one is ld.global or st.global of the converted address
  std::set<std::string> global_regs;
  // the registers of global_regs made from a kernel's `const T *__restrict__` parameter (the IR's (noalias-ro), addr_space
  // 'R'): nothing writes that memory during the launch, so a load through one is ld.global.nc, as nvcc's (LDG.E.CONSTANT:
  // the read-only data cache, and ptxas may move the load across stores)
  std::set<std::string> nc_regs;
  // [shared-state address] of a generic register in shared_regs, or "" (the access stays generic)
  std::string shared_access(const std::string &areg);
  // the registers that hold a generic address of the frame (a slot, and offsets and casts of it) => the register of the
  // same address in the local state space, computed beside it from spl: a load or store through one is ld.local or
  // st.local of that address, as nvcc's accesses of a local array (ptxas then knows the access is the thread's own memory,
  // LDL/STL with an immediate offset, and not a generic one that may be shared or global)
  std::map<std::string, std::string> local_regs;
  std::string spl;  // the PTX register holding the frame's local-space address ("" when the frame is not set up)
  // [local-state address] of a generic register in local_regs, or ""
  std::string local_access(const std::string &areg);
  // ".shared" or ".local" with its converted address in at, or "" with at the generic [areg]
  std::string space_of(const std::string &areg, std::string &at);
  // space_of for a load: ".global.nc" for a register of nc_regs
  std::string load_space_of(const std::string &areg, std::string &at);
  // register => the kernel parameter (its PTX name) and byte offset its address is: a byval parameter read in place, by
  // ld.param, instead of through a frame copy (Fn::compile, byval_param_in_place)
  std::map<std::string, std::pair<std::string, long long>> param_addr;
  std::string trace_scope;  // the inlined function whose body is being compiled (LOCAL_TRACE): the owner of a slot name
  // register => (register, constant): an int that is another plus a constant, for the element addresses (lower_mem's index)
  std::map<std::string, std::pair<std::string, long long>> add_regs;
  std::set<std::string> add_slot_regs;  // the keys of add_regs that are promoted slots (forgotten at control flow)
  std::map<std::string, long long> const_regs;  // register => the constant it was loaded with (a counter in an unrolled copy)
  // Struct slots in registers (--struct-slots): sra_slots are the slots whose fields are registers (sra_fields, keyed
  // "@SCOPE:SLOT|OFF|PTX"); a pointer slot that holds the address of one is a carrier (carrier_slots, its value in
  // carrier_val). An alias token "@SCOPE:SLOT+OFF" names an address in one of those slots: it is a value with no register.
  std::set<std::string> sra_slots;
  int sra_scope = 0;
  std::map<std::string, RegInfo> sra_fields;
  std::set<std::string> carrier_slots;
  std::map<std::string, std::string> carrier_val;
  // The alias token of x (a slot in sra_slots, or a register holding a token), or "" when x is not one.
  std::string token_value(const Node &x) const;
  // The alias token of a let's value (the address of a field, a copy of a token, a load of a carrier), or "".
  std::string token_rhs(const Node &v) const;
  // The field register that an access of type ty through addr reaches, or null when addr is not an alias token.
  const RegInfo *sra_field(const Node &addr, const Ty &ty) const;
  const RegInfo *sra_zero_store(const Node &addr, const Ty &ty, const Node &val);
  const RegInfo *sra_zero_range(const std::string &tok, long long n);
  // The 4-byte field register at byte off of an alias token (a copy moves a struct word by word through these).
  const RegInfo *sra_word(const std::string &tok, long long off, long long w) const;
  // The 16-bit register of the 2-byte integer field at byte off of an alias token, or null when there is none. A 4-byte
  // integer field over two of them has the ptx "{%hLO, %hHI}" (Fn::plan_struct_slots): it is read and written by mov.b32's
  // packing and unpacking, as nvcc's half2 is.
  const RegInfo *sra_half(const std::string &tok, long long off) const;
  // The code that reads or writes a field register as a 32-bit word (a packed pair of halves, or a register).
  std::string field_get32(const RegInfo &f);
  void field_put32(const RegInfo &f, const std::string &v);
  std::string sp = "%sp";                       // the PTX register holding the frame's generic address
  const ModuleSymbols *mod = nullptr;           // the module's data symbols (the @name operands), null when none
  // The module's functions by PTX name: true for a kernel (the `&name` operands are the functions' addresses), null when none.
  const std::map<std::string, bool> *functions = nullptr;

  void emit(const std::string &s);
  std::string fresh(const std::string &cls);
  std::string new_label();

  Operand operand(const Node &x);
  std::string reg_of(const std::string &op, const Ty &ty);
  std::string ir_reg(const std::string &name, const Ty &ty);
  void expect(const Ty &dty, const Ty &ty);

  // The Ruby's rval branches for the arithmetic, comparison and conversion forms: returns false when h is not one of
  // them (the caller then tries the other groups). dest is the PTX register the value is stored in.
  bool arith(const std::string &h, const Node &x, const std::string &dest, const Ty &dty);

  void checked_div(const std::string &op, const std::string &dest, const Ty &ty, const Node &xa, const Node &xb);
  void checked_shift(const std::string &op, const std::string &dest, const Ty &ty, const Node &xa, const Node &xb);
  void compare(const std::string &op, const std::string &dest, const Ty &ty, const Node &xa, const Node &xb);
  void int_convert(const std::string &dest, const Ty &ty, const std::string &a, const Ty &aty);
  void float_to_int(const std::string &dest, const Ty &ty, const std::string &a, const Ty &aty);
  void canon(const std::string &dest, const Ty &t);

  // The Ruby's rval branches for the memory forms: load, load.v, bitcast (to a pointer), offset and index. Returns false
  // when h is not one of them.
  bool memory(const std::string &h, const Node &x, const std::string &dest, const Ty &dty);
  // The register of a promoted slot, when addr is the slot's operand ($name); null otherwise.
  const RegInfo *promoted_slot(const Node &addr) const;
  // The Ruby's stmt branches for store and store.v. Returns false when h is not one of them.
  bool store_stmt(const std::string &h, const Node &s);
  // The @name operand: its address through cvta (the Ruby's operand for the module's data symbols).
  Operand module_operand(const Node &x);

  // The Ruby's rval "call" branch for the device intrinsics (special-register reads), the warp shuffles, votes and
  // reduce, and the atomics (device_builtin). Returns false for any other callee (the module's call_site, printf and
  // the dynamic shared address are not ported): the caller then falls through, as the Ruby does.
  bool call(const Node &x, const std::string &dest, const Ty &dty);
  // The Ruby's stmt branch for ptx-asm (ptx_asm): an inline PTX statement.
  void asm_stmt(const Node &s);

 private:
  void device_builtin(const std::string &name, const Node &x, const std::string &dest, const Ty &ty);
  void full_mask(const Node &op, const std::string &name);
};
