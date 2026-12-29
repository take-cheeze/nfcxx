#!/usr/bin/env bash
# The IR-to-IR inliner (scripts/pathb-ir-opt.rb, docs/notes/pathb-ir-passes.md) on helper.ir: the output must match its golden
# and must have no call of the inlined function left. The end-to-end check is the SYCL suite with the pass on:
# NFCXX_IR_OPT=inline tests/sycl/run.sh (the Vulkan programs), which must give the same results as without it.
set -uo pipefail
cd "$(dirname "$0")"
root=$(cd ../.. && pwd)
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
fail=0
# The SSA converter that checks the results below: its native mrbbc build when one is built and fresh (scripts/mrb.rb --which;
# the runtime settings meant for programs under test are not its), else CRuby.
pathb_ssa_exe=$(ruby "$root/scripts/mrb.rb" --which "$root/scripts/pathb-ssa.rb") || exit 1
pathb_ssa() {
  if [ -n "$pathb_ssa_exe" ]; then
    env -u MRBBC_GC_THRESHOLD -u MRBBC_GC_STATS "$pathb_ssa_exe" "$@"
  else
    ruby "$root/scripts/pathb-ssa.rb" "$@"
  fi
}
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --inline helper.ir > "$out/helper_inline.ir" || fail=1
if diff -u helper_inline.golden.ir "$out/helper_inline.ir"; then echo "inline helper: ok"; else echo "inline helper: FAIL"; fail=1; fi
if grep -q '(call int &"square"' "$out/helper_inline.ir"; then echo "inline helper: FAIL (square still called)"; fail=1; fi
# The caps count weighted nodes (--cost=weighted, the default): slots and other declarations are free, so a callee that is mostly
# declarations is inlined under a small --max-callee, and the plain node count (--cost=nodes) refuses it.
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --inline --max-callee=12 weighted_cost.ir > "$out/wc_w.ir" || fail=1
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --inline --max-callee=12 --cost=nodes weighted_cost.ir > "$out/wc_n.ir" || fail=1
if ! grep -q '(call int &"decls"' "$out/wc_w.ir" && grep -q '(call int &"decls"' "$out/wc_n.ir"; then echo "weighted cost: ok"; else echo "weighted cost: FAIL"; fail=1; fi
# Past --max-growth only a tiny callee (--max-tiny, default 16) is still inlined: with a budget of half the module, the tiny
# callee goes in and, with --max-tiny=0, it stays a call.
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --inline --max-growth=0.5 weighted_cost.ir > "$out/tiny_on.ir" || fail=1
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --inline --max-growth=0.5 --max-tiny=0 weighted_cost.ir > "$out/tiny_off.ir" || fail=1
if ! grep -q '(call int &"decls"' "$out/tiny_on.ir" && grep -q '(call int &"decls"' "$out/tiny_off.ir"; then echo "tiny callee: ok"; else echo "tiny callee: FAIL"; fail=1; fi
# Small struct helpers carrying nonnull/sret/eval/return scaffolding stay under --max-tiny (16) and still inline past --max-growth.
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --inline --max-growth=0.5 tiny_struct_ops.ir > "$out/tiny_struct_on.ir" || fail=1
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --inline --max-growth=0.5 --max-tiny=0 tiny_struct_ops.ir > "$out/tiny_struct_off.ir" || fail=1
if ! grep -q '(call ' "$out/tiny_struct_on.ir" && grep -q '(call double &"vec_dot"' "$out/tiny_struct_off.ir" && grep -q '(call void &"vec_scale"' "$out/tiny_struct_off.ir"; then
  echo "tiny struct helpers: ok"; else echo "tiny struct helpers: FAIL"; fail=1; fi
# Tiers: the small callees go in before the budget is spent on big ones. "first" calls a 100-op callee and "second" a 25-op one;
# with a tight budget the big inline would use it up before "second" is reached, so without tiers "second" stays a call.
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --inline --max-growth=1.3 tiers.ir > "$out/tiers_on.ir" || fail=1
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --inline --max-growth=1.3 --tiers= tiers.ir > "$out/tiers_off.ir" || fail=1
if ! grep -q '(call int &"mid"' "$out/tiers_on.ir" && grep -q '(call int &"mid"' "$out/tiers_off.ir"; then echo "inline tiers: ok"; else echo "inline tiers: FAIL"; fail=1; fi
# --max-plain-growth: past it an ordinary function stays a call, and a tiny callee and a C++ inline function or template (weak)
# still go in; "weak attr" (__attribute__((weak))) is ordinary.
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --inline --max-growth=9 --max-plain-growth=0.5 tiers.ir > "$out/plain_on.ir" 2> "$out/plain_on.err" || fail=1
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --inline --max-growth=9 tiers.ir > "$out/plain_off.ir" || fail=1
sed '/^(function "mid"/a\  (weak)' tiers.ir > "$out/tiers_weak.ir"
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --inline --max-growth=9 --max-plain-growth=0.5 "$out/tiers_weak.ir" > "$out/plain_weak.ir" || fail=1
if grep -q '(call int &"mid"' "$out/plain_on.ir" && ! grep -q '(call int &"mid"' "$out/plain_off.ir" && ! grep -q '(call int &"mid"' "$out/plain_weak.ir"; then echo "plain growth: ok"; else echo "plain growth: FAIL"; fail=1; fi
# --device-module: a callee over --max-callee is still inlined where the call passes the address of a local array ("acc" with
# k's `float sum[4]`, which then can be scalar-replaced), not where it passes another pointer ("acc2"), nor a callee that
# calls one over the cap itself ("wrap", which calls acc2); without --device-module they all stay calls.
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --inline --max-callee=4 --tiers= --device-module slot_arg.ir | grep '^(function "k"' > "$out/slot_arg_dev.ir" || fail=1
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --inline --max-callee=4 --tiers= slot_arg.ir | grep '^(function "k"' > "$out/slot_arg_host.ir" || fail=1
if ! grep -q '(call void &"acc" ' "$out/slot_arg_dev.ir" && grep -q '(call void &"acc2" ' "$out/slot_arg_dev.ir" \
   && grep -q '(call void &"wrap" ' "$out/slot_arg_dev.ir" && grep -q '(call void &"acc" ' "$out/slot_arg_host.ir"; then
  echo "local array argument: ok"
else
  echo "local array argument: FAIL"; fail=1
fi
# The same file through the whole pipeline (inline, then scalar replacement with constant propagation and unrolling): the
# golden tests/pathb-ir-opt/helper_sroa.golden.ir.
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --inline --sroa helper.ir > "$out/helper_sroa.ir" || fail=1
if diff -u helper_sroa.golden.ir "$out/helper_sroa.ir"; then echo "inline+sroa helper: ok"; else echo "inline+sroa helper: FAIL"; fail=1; fi
# The constant fold of wadd on int wraps (2147483647 + 1 is -2147483648), and a set of the index register after its bounds check
# keeps the index (no fold to offset 0).
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --inline --sroa wadd_set.ir > "$out/wadd_set.ir" || fail=1
if grep -q '(const int -2147483648)' "$out/wadd_set.ir"; then echo "wadd wrap: ok"; else echo "wadd wrap: FAIL"; fail=1; fi
if grep -q '(index %0 %1 4)' "$out/wadd_set.ir" && ! grep -q '(offset %0 0)' "$out/wadd_set.ir"; then echo "set after bounds: ok"; else echo "set after bounds: FAIL"; fail=1; fi
# An inlined callee that asks for a sub-group size (a top-level sycl-kernel-attr) gives its caller that attr: the emitter reads
# the attr of the functions a kernel reaches, and the callee is no longer reached once it is inlined.
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --inline subgroup_attr.ir > "$out/subgroup_attr.ir" || fail=1
if grep -q '(sycl-kernel-attr "entry" (reqd-sub-group-size 32))' "$out/subgroup_attr.ir"; then echo "subgroup attr through inline: ok"; else echo "subgroup attr through inline: FAIL"; fail=1; fi
# Two byval parameters of one callee that share a name (the front end names unnamed temporaries "tmp") get two slots of distinct
# names in the caller, not one name twice.
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --inline byval_names.ir > "$out/byval_names.ir" || fail=1
if [ "$(grep -o '(slot "tmp\.byval[0-9]\.i[0-9]*"' "$out/byval_names.ir" | sort | uniq -d | wc -l)" = 0 ] && [ "$(grep -o '(slot "tmp\.byval[0-9]\.i[0-9]*"' "$out/byval_names.ir" | wc -l)" = 2 ]; then echo "byval slot names: ok"; else echo "byval slot names: FAIL"; fail=1; fi
# A 12-byte struct of alignment 4 (a uint3) copied out with a gap of 8 bytes at its start: the filler field must not be 8 bytes
# wide (a 64-bit access to an object 4 mod 8 is misaligned on the GPU; the old pass gave one unsigned_long field).
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --inline --sroa align4_copy.ir > "$out/align4.ir" || fail=1
if grep -q "unsigned_long" "$out/align4.ir"; then echo "align-4 filler: FAIL (an 8-byte field)"; fail=1; else echo "align-4 filler: ok"; fi
# A struct-returning callee (its result is an sret parameter) is inlined: the callee's store goes to the slot the call passed.
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --inline sret_inline.ir > "$out/sret_inline.ir" || fail=1
if ! grep -q '(call' "$out/sret_inline.ir" && grep -q '(store int $"tmp" %0)' "$out/sret_inline.ir"; then echo "sret inline: ok"; else echo "sret inline: FAIL"; fail=1; fi
# A return at the end of nested trailing blocks is in tail position: the callee is inlined.
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --inline tail_block.ir > "$out/tail_block.ir" || fail=1
if ! grep -q '(call' "$out/tail_block.ir" && grep -q '(wadd int %0 %0)' "$out/tail_block.ir"; then echo "tail-block return: ok"; else echo "tail-block return: FAIL"; fail=1; fi
# An early-returning callee is inlined as a loop that runs once: each return stores the result slot and breaks. A callee whose
# return is inside one of its loops is inlined too, with a done flag that a test after that loop reads.
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --inline early_return.ir > "$out/early_return.ir" || fail=1
if ! grep -q '(call int &"clamp0"' "$out/early_return.ir" && grep -q '(block (store int $"inl.ret.i1" (const int 0)) (break))' "$out/early_return.ir" \
   && grep -q '(let %1 int (load int $"inl.ret.i1"))' "$out/early_return.ir" && ! grep -q '(call' "$out/early_return.ir" \
   && grep -q '(store bool $"inl.done.i2" (const bool 1))' "$out/early_return.ir"; then
  echo "early return: ok"; else echo "early return: FAIL"; fail=1; fi
# Returns inside loops and switches (a nested loop, a switch in a loop with a continue, a loop in a switch of a void callee):
# after inlining, and after inlining and scalar replacement, main gives the results of the C program in return_in_loop.args
# (computed by gcc from the same functions), in the structured interpreter and in the SSA form of scripts/pathb-ssa.rb.
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --inline return_in_loop.ir > "$out/ril.ir" || fail=1
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --inline --sroa return_in_loop.ir > "$out/ril_sroa.ir" || fail=1
ril=ok
grep -q '(call' "$out/ril.ir" && ril="FAIL (a call is left)"
while read -r inp _ want; do
  for f in ril ril_sroa; do
    got=$(pathb_ssa --run $inp "$out/$f.ir" 2>&1)
    [ "$got" = "structured=$want ssa=$want" ] || ril="FAIL ($f.ir on $inp: $got, want $want)"
  done
done < return_in_loop.args
echo "return in a loop or switch: $ril"; [ "$ril" = ok ] || fail=1
# The unroller (--sroa): a counter stepped by wmul, by +16 (unsigned long), down by 1 (unsigned, `3 <= j`), a loop of no trip,
# and `0 < mask` with mask >>= 1 (shr) are unrolled; the loop whose counter is written through a pointer stays. main gives the
# results of the C program in unroll.args (gcc); the interpreter has no cshr, so shr is checked by its shape (four copies).
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --sroa unroll.ir > "$out/unroll.ir" || fail=1
un=ok
[ "$(grep -o '(loop' "$out/unroll.ir" | wc -l)" = 1 ] || un="FAIL (want one loop left)"
[ "$(grep -o '(cshr' "$out/unroll.ir" | wc -l)" = 4 ] || un="FAIL (want four shr copies)"
while read -r inp _ want; do
  got=$(pathb_ssa --run $inp "$out/unroll.ir" 2>&1)
  [ "$got" = "structured=$want ssa=$want" ] || un="FAIL (on $inp: $got, want $want)"
done < unroll.args
echo "unroll: $un"; [ "$un" = ok ] || fail=1
# --prune-unused: the roots are what another object can see (external, constructor); a weak or static function stays only
# when a root reaches it by name (helper: called, via_table: named by a reached table), the others go.
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --prune-unused prune_unused.ir > "$out/prune_unused.ir" || fail=1
if [ "$(grep -o '^(function "[^"]*"' "$out/prune_unused.ir" | tr '\n' ' ')" = '(function "via_table" (function "helper" (function "api" (function "ctor_fn" ' ] \
   && grep -q '^(global "tab"' "$out/prune_unused.ir" && ! grep -q '^(global "dead_tab"' "$out/prune_unused.ir"; then echo "prune unused: ok"; else echo "prune unused: FAIL"; fail=1; fi
# --prune-unreachable: the function no root reaches goes; one called by the entry, one whose address it takes, and one a named global's
# initializer names stay.
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --prune-unreachable=__nfcxx_sycl_entry_ prune.ir > "$out/prune.ir" || fail=1
if [ "$(grep -o '^(function "[^"]*"' "$out/prune.ir" | tr '\n' ' ')" = '(function "virt" (function "fp_target" (function "used" (function "__nfcxx_sycl_entry_k" ' ] \
   && grep -q '^(global "vt"' "$out/prune.ir" && ! grep -q '^(global "dead"' "$out/prune.ir"; then echo "prune unreachable: ok"; else echo "prune unreachable: FAIL"; fail=1; fi
# The EH state globals: their stores go, their loads become null (a pointer) or 0; the slot stores stay for the later passes.
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --strip-eh strip_eh.ir > "$out/strip_eh.ir" || fail=1
if ! grep '(function' "$out/strip_eh.ir" | grep -q 'eh_' && grep -q '(let %1 (ptr (struct "__C8")) (null (ptr (struct "__C8"))))' "$out/strip_eh.ir" \
   && grep -q '(let %2 unsigned_short (const unsigned_short 0))' "$out/strip_eh.ir"; then echo "strip eh: ok"; else echo "strip eh: FAIL"; fail=1; fi
# A function with no call drops its EH stack entry (slot, push, pop); one with a call keeps it.
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --strip-leaf-eh strip_leaf_eh.ir > "$out/strip_leaf_eh.ir" || fail=1
if ! grep '^(function "_ZNK1A3getEv"' "$out/strip_leaf_eh.ir" | grep -q '__C8' \
   && grep '^(function "withcall"' "$out/strip_leaf_eh.ir" | grep -q '(slot "tmp.1" (struct "__C8")'; then echo "strip leaf eh: ok"; else echo "strip leaf eh: FAIL"; fail=1; fi
# A function whose calls all go to functions that cannot throw (here one that only makes an atomic call) loses its frame too;
# the one that calls an unknown external function (withcall) keeps it.
if ! grep '^(function "vialeaf"' "$out/strip_leaf_eh.ir" | grep -q '__C8' && ! grep '^(function "leafonly"' "$out/strip_leaf_eh.ir" | grep -q '__C8' \
   && grep '^(function "withcall"' "$out/strip_leaf_eh.ir" | grep -q '__C8'; then echo "strip nothrow callers: ok"; else echo "strip nothrow callers: FAIL"; fail=1; fi
# A cleanup frame (kind 1) is set up and read back through chains of offsets of its address: those go with it. A destructor whose
# only call is to a guarded (noexcept) function loses both of its frames; the guarded function, which calls an unknown one, keeps its own.
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --strip-leaf-eh strip_kind1.ir > "$out/strip_kind1.ir" || fail=1
if ! grep '^(function "dtor_like"' "$out/strip_kind1.ir" | grep -q '__C9\|__eh_curr_region' \
   && grep '^(function "guarded_member"' "$out/strip_kind1.ir" | grep -q '(slot "tmp.1" (struct "__C9")'; then echo "strip kind 1 frame: ok"; else echo "strip kind 1 frame: FAIL"; fail=1; fi
# A call of a function that never returns (an assertion failure) lets nothing out; an unknown project function does, unless
# --nothrow-extern names it.
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --strip-leaf-eh --nothrow-extern=proj_abort strip_kind1.ir > "$out/strip_kind1b.ir" || fail=1
if ! grep '^(function "asserter"' "$out/strip_kind1.ir" | grep -q '__C9' && grep '^(function "projabort"' "$out/strip_kind1.ir" | grep -q '__C9' \
   && ! grep '^(function "projabort"' "$out/strip_kind1b.ir" | grep -q '__C9'; then echo "nothrow externs: ok"; else echo "nothrow externs: FAIL"; fail=1; fi
# Scalar replacement through a `this` slot: a pointer slot stored twice with one array's address reads as that address, a memcpy
# of a constant size is a copy, and the arrays become scalar slots.
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --sroa sroa_this.ir > "$out/sroa_this.ir" || fail=1
if grep -q '(slot "v.f4" int 4 4)' "$out/sroa_this.ir" && grep -q '(slot "w.f4" int 4 4)' "$out/sroa_this.ir" && ! grep -q 'memcpy\|(store (ptr int) \$"self"' "$out/sroa_this.ir"; then
  echo "sroa through this: ok"; else echo "sroa through this: FAIL"; fail=1; fi
# Store-to-load forwarding: the load after the store takes the stored value; the load after the call does not.
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --forward forward.ir > "$out/forward.ir" || fail=1
if grep -q '(let %1 int %0)' "$out/forward.ir" && grep -q '(let %2 int (load int $"x"))' "$out/forward.ir"; then echo "forward: ok"; else echo "forward: FAIL"; fail=1; fi
# --shrink-eh-frames: an EH entry whose uses are loads and stores at constant offsets (and the push on the EH stack top) is cut to
# the bytes written: 16 for a noexcept function's (next, kind), 48 for a function's (the region table ends at byte 42). A try
# block's entry, whose jmp_buf address goes to _setjmp, and a frame that is copied stay whole.
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --shrink-eh-frames strip_kind1.ir > "$out/shrink_kind1.ir" || fail=1
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --shrink-eh-frames shrink_eh.ir > "$out/shrink_eh.ir" || fail=1
if grep '^(function "dtor_like"' "$out/shrink_kind1.ir" | grep -q '(slot "tmp.1" (struct "__C9") 16 8) (slot "tmp.2" (struct "__C9") 48 8)' \
   && grep '^(function "tryfn"' "$out/shrink_eh.ir" | grep -q '(slot "tmp.1" (struct "__C9") 240 8)' \
   && grep '^(function "copied"' "$out/shrink_eh.ir" | grep -q '(slot "tmp.1" (struct "__C9") 240 8) (slot "tmp.2" (struct "__C9") 240 8)'; then
  echo "shrink eh frames: ok"; else echo "shrink eh frames: FAIL"; fail=1; fi
# --scope-facts: each inlined body is bracketed by (life-start $"x.iK") and (life-end $"x.iK") for the slots it hoists, and nothing
# is added without the flag.
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --inline --scope-facts early_return.ir > "$out/early_facts.ir" || fail=1
if grep -q '(life-start $"inl.ret.i1")' "$out/early_facts.ir" && grep -q '(life-end $"inl.ret.i1")' "$out/early_facts.ir" \
   && ! grep -q 'life-' "$out/early_return.ir"; then echo "scope facts: ok"; else echo "scope facts: FAIL"; fail=1; fi
# A callee with a goto and a label is inlined, and each copy's labels get a suffix of their own: two calls of it leave no call
# and two different label names (the asm goto of the kernel's static_cpu_has is such a callee).
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --inline goto_inline.ir > "$out/goto_inline.ir" || fail=1
if ! grep -q '(call' "$out/goto_inline.ir" && [ "$(grep -o '(label "yes\.i[0-9]*")' "$out/goto_inline.ir" | sort -u | wc -l)" = 2 ] \
   && [ "$(grep -o '(goto "yes\.i[0-9]*")' "$out/goto_inline.ir" | sort -u | wc -l)" = 2 ]; then echo "goto and label inline: ok"; else echo "goto and label inline: FAIL"; fail=1; fi
# A counted loop whose body holds a label is not unrolled (every copy would define the label: "terminated twice" in the SSA
# converter; QuickJS's js_create_resolving_functions jumps to `fail` from inside its own loop): one label, the loop stays.
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --no-prune --sroa unroll_label.ir > "$out/unroll_label.ir" || fail=1
if [ "$(grep -o '(label "fail")' "$out/unroll_label.ir" | wc -l)" = 1 ] && [ "$(grep -o '(loop' "$out/unroll_label.ir" | wc -l)" = 1 ]; then echo "no unroll over a label: ok"; else echo "no unroll over a label: FAIL"; fail=1; fi
# A whole copy joins two slots into one group: a struct of an unsigned short copied to a char2 and read a byte at a time
# has no one layout (the short at 0, chars at 0 and 1), so neither is replaced. Before, the char at 0 overwrote the short
# in the group's fields, the short was stored to a 1-byte field and byte 1 was never written (cuda_fp4.h's
# __nv_fp4x4_e2m1 read through char2 in llama.cpp's nvfp4 activation quantization).
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --no-prune --sroa sroa_group_types.ir > "$out/sroa_group_types.ir" || fail=1
if grep -q '(slot "q" (struct "fp4x4") 2 2)' "$out/sroa_group_types.ir" && ! grep -q '"q.f0"' "$out/sroa_group_types.ir"; then
  echo "sroa group field types: ok"; else echo "sroa group field types: FAIL"; fail=1; fi
# --device-module: an object filled by a 16-byte copy of alignment 16 stays whole (pathb-ptx-emit moves it with one ld.v4);
# a copy in of alignment 8 into unsigned short fields loads one 8-byte word and takes each field's bits from it. Without
# --device-module both are split field by field.
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --no-prune --sroa --device-module sroa_wide_copy.ir > "$out/sroa_wide_dev.ir" || fail=1
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --no-prune --sroa sroa_wide_copy.ir > "$out/sroa_wide_host.ir" || fail=1
if grep -q '(copy 16 $"t" %0 16)' "$out/sroa_wide_dev.ir" && [ "$(grep -o '(load unsigned_long ' "$out/sroa_wide_dev.ir" | wc -l)" = 1 ] \
   && ! grep '^(function "k8"' "$out/sroa_wide_dev.ir" | grep -q '(load unsigned_short %' && grep -q '"t.f0"' "$out/sroa_wide_host.ir" \
   && ! grep -q 'unsigned_long' "$out/sroa_wide_host.ir"; then
  echo "sroa wide copy in: ok"; else echo "sroa wide copy in: FAIL"; fail=1; fi
# --kernel-roots=FILE (the CUDA driver's <dev>.kernels, source names: k is the C++ function _Z1kPii): the functions the
# listed kernels do not reach are dropped (a template instance nothing calls, a static helper, a function not listed);
# every global stays (the image registers them). A listed name that matches no function keeps everything.
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --kernel-roots=kernel_roots.kernels --sroa --device-module kernel_roots.ir \
  > "$out/kernel_roots.ir" || fail=1
printf 'k\nnosuch\n' > "$out/nosuch.kernels"
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --kernel-roots="$out/nosuch.kernels" --sroa --device-module kernel_roots.ir \
  > "$out/kernel_roots_all.ir" || fail=1
if [ "$(grep -oE '^\((function|global) "[^"]+"' "$out/kernel_roots.ir" | tr '\n' ' ')" = '(global "g_table" (function "used_helper" (function "_Z1kPii" ' ] \
   && [ "$(grep -c '^(function' "$out/kernel_roots_all.ir")" = 5 ]; then
  echo "kernel roots: ok"; else echo "kernel roots: FAIL"; fail=1; fi
# const_flow.ir (--device-module): a const table's element at a constant place is its value, but not at a variable one, nor one
# the host may set (a section) or a kernel may write; a switch on a constant inside a loop that runs once leaves only the
# address its case makes, so the struct goes; a struct zeroed by words that has a bool field goes too. For the host none does.
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --no-prune --sroa --device-module const_flow.ir > "$out/const_flow.ir" || fail=1
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --no-prune --sroa const_flow.ir > "$out/const_flow_host.ir" || fail=1
cf() { grep "^(function \"$1\"" "$out/const_flow.ir"; }
if [ "$(cf tables | grep -o '(load float' | wc -l)" = 3 ] && cf tables | grep -q '(const float 2.5)' \
   && ! cf member | grep -qE '\(switch|\(loop|struct "V"' && ! cf zeroed | grep -q 'struct "S"' \
   && grep '^(function "member"' "$out/const_flow_host.ir" | grep -q '(switch' \
   && [ "$(grep '^(function "tables"' "$out/const_flow_host.ir" | grep -o '(load float' | wc -l)" = 4 ]; then
  echo "constant tables and control flow: ok"; else echo "constant tables and control flow: FAIL"; fail=1; fi
# sroa_cut.ir (--device-module): a word of which a copy takes a part is cut at the part's edges into the widest pieces: two of 4
# bytes, or 2, 2 and 4; not into bytes
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --no-prune --sroa --device-module sroa_cut.ir > "$out/sroa_cut.ir" || fail=1
cut_of() { grep "^(function \"$1\"" "$out/sroa_cut.ir" | grep -oE '\(slot "p\.f[0-9]+" [a-z_]+' | sed 's/.*"p\.//; s/"//' | sort | xargs; }
if [ "$(cut_of word)" = "f0 unsigned_int f4 unsigned_int" ] && [ "$(cut_of half)" = "f0 unsigned_short f2 unsigned_short f4 unsigned_int" ]; then
  echo "a word cut by a copy: ok"; else echo "a word cut by a copy: FAIL: $(cut_of word), $(cut_of half)"; fail=1; fi
# const_jump.ir: a slot's constant is not known after a label (a goto comes from another place) nor at a case (the switch comes
# from its head); what the switch does not store still is.
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --no-prune --sroa const_jump.ir > "$out/const_jump.ir" || fail=1
if grep '^(function "after_label"' "$out/const_jump.ir" | grep -q '(let %2 int (load int $"r"))' \
   && grep '^(function "into_case"' "$out/const_jump.ir" | grep -q '(let %1 int (load int $"r")).*(wadd int %1 (const int 7))'; then
  echo "constants across jumps: ok"; else echo "constants across jumps: FAIL"; fail=1; fi
# --unswitch (with --device-module): flag_loop tests the slot "use", which the loop never writes and whose address is not
# taken, so the loop becomes two copies under one test before it; the then copy has the if's statements as a block, the
# else copy an empty block and fresh registers. flag_written stores to "use" in the loop and flag_escapes passes its
# address to a call: both keep their one loop. Without --device-module nothing changes.
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --no-prune --device-module --unswitch unswitch.ir > "$out/unswitch.ir" || fail=1
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --no-prune --unswitch unswitch.ir > "$out/unswitch_host.ir" || fail=1
us_fn() { grep "^(function \"$1\"" "$2"; }
if us_fn flag_loop "$out/unswitch.ir" | grep -q '(block (let %24 bool (load bool $"use")) (if %24 (then (loop' \
   && [ "$(us_fn flag_loop "$out/unswitch.ir" | grep -o '(loop' | wc -l)" = 2 ] \
   && us_fn flag_loop "$out/unswitch.ir" | grep -q '(block (let %10 int (load int $"s")) (let %11 int (wadd int %10 %6)) (store int $"s" %11))' \
   && us_fn flag_loop "$out/unswitch.ir" | grep -q '(let %21 bool (load bool $"use")) (block))' \
   && [ "$(us_fn flag_written "$out/unswitch.ir" | grep -o '(loop' | wc -l)" = 1 ] \
   && [ "$(us_fn flag_escapes "$out/unswitch.ir" | grep -o '(loop' | wc -l)" = 1 ] \
   && [ "$(grep -o '(loop' "$out/unswitch_host.ir" | wc -l)" = 7 ]; then
  echo "unswitch: ok"; else echo "unswitch: FAIL"; fail=1; fi
# warp_loop's two loops have a shuffle. As a kernel, the one that tests a parameter becomes two copies and the one that tests
# the thread's id stays one: the warp's threads would shuffle in different copies. Not known to be a kernel, both stay.
# A field of a struct parameter is the same for every thread (warp_field) unless the kernel writes it (warp_field_written).
printf 'warp_loop\nwarp_field\nwarp_field_written\n' > "$out/warp.kernels"
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --kernel-roots="$out/warp.kernels" --device-module --unswitch unswitch.ir > "$out/unswitch_warp.ir" || fail=1
wl=$(us_fn warp_loop "$out/unswitch_warp.ir")
if [ "$(grep -o '(loop' <<< "$wl" | wc -l)" = 3 ] \
   && [ "$(grep -oE '\(load bool \$"(use|edge)"\)\) \(if %[0-9]+ \(then \(loop' <<< "$wl" | grep -c use)" = 1 ] \
   && ! grep -qE '\(load bool \$"edge"\)\) \(if %[0-9]+ \(then \(loop' <<< "$wl" \
   && [ "$(us_fn warp_field "$out/unswitch_warp.ir" | grep -o '(loop' | wc -l)" = 2 ] \
   && [ "$(us_fn warp_field_written "$out/unswitch_warp.ir" | grep -o '(loop' | wc -l)" = 1 ] \
   && [ "$(us_fn warp_loop "$out/unswitch.ir" | grep -o '(loop' | wc -l)" = 2 ]; then
  echo "unswitch with a shuffle: ok"; else echo "unswitch with a shuffle: FAIL"; fail=1; fi
# label_loop's goto and label stay in the loop: the else copy's are renamed (sw.end.ius0), and the #pragma unroll marker
# before its for-block is in both arms, each before a for-block of its own. goto_out jumps out of its loop: one loop.
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --no-prune --device-module --unswitch unswitch_label.ir > "$out/unswitch_label.ir" || fail=1
ul=$(us_fn label_loop "$out/unswitch_label.ir")
if [ "$(echo "$ul" | grep -o '(loop' | wc -l)" = 2 ] && echo "$ul" | grep -q '(goto "sw.end.ius0")' \
   && echo "$ul" | grep -q '(label "sw.end.ius0")' && [ "$(echo "$ul" | grep -o '(label "sw.end")' | wc -l)" = 1 ] \
   && echo "$ul" | grep -q '(then (eval (call void &"__nfcxx_unroll")) (block (store int $"i" (const int 0)) (loop' \
   && echo "$ul" | grep -q '(else (eval (call void &"__nfcxx_unroll")) (block (store int $"i" (const int 0)) (loop' \
   && [ "$(us_fn goto_out "$out/unswitch_label.ir" | grep -o '(loop' | wc -l)" = 1 ]; then
  echo "unswitch labels: ok"; else echo "unswitch labels: FAIL"; fail=1; fi
# --runtime-unroll (with --device-module): strided_sum's signed counter counts up by 64 to a bound in a slot the loop never
# writes: the trips left are odd when ((n - i - 1) >> 6) & 1 is 0, and then one runs before the loop (%21), which runs two
# trips a round under its one test, with no step. unsigned_sum's counter is unsigned (it may wrap): its loop tests the next
# trip (%11, the counter plus 64, against the bound) before its body, two trips under the test, the last trip and a break
# otherwise. bound_written stores its bound in the loop, warp_op's body has a warp shuffle (a test would split the warp),
# nested's outer loop has a loop in it, and marked's loop is the one of a #pragma unroll (the emitter unrolls it
# whole): they stay as they were (nested's inner loop is unrolled). Without --device-module nothing changes. strided_sum's
# step is nadd (pathb-dump --nsw: the signed counter does not overflow); as a wrapping wadd (NFCXX_CUDA_NSW=0) the trip
# count is not computed: the loop tests the next trip before each body, as unsigned_sum's.
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --no-prune --device-module --runtime-unroll runtime_unroll.ir > "$out/ru.ir" || fail=1
sed 's/(let %12 int (nadd int %11 (const int 64)))/(let %12 int (wadd int %11 (const int 64)))/' runtime_unroll.ir > "$out/ru_wrap_in.ir"
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --no-prune --device-module --runtime-unroll "$out/ru_wrap_in.ir" > "$out/ru_wrap.ir" || fail=1
rw=$(us_fn strided_sum "$out/ru_wrap.ir")
if ! echo "$rw" | grep -q 'cshr' && echo "$rw" | grep -qF '(wadd int %3 (const int 64))' && [ "$(echo "$rw" | grep -o '(index %0 ' | wc -l)" = 3 ]; then
  echo "runtime unroll of a wrapping counter: ok"; else echo "runtime unroll of a wrapping counter: FAIL"; fail=1; fi
"${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --no-prune --runtime-unroll runtime_unroll.ir > "$out/ru_host.ir" || fail=1
ru=$(us_fn strided_sum "$out/ru.ir")
uu=$(us_fn unsigned_sum "$out/ru.ir")
if echo "$ru" | grep -qF '(let %19 unsigned_int (cshr unsigned_int %18 (const int 6))) (let %20 unsigned_int (and unsigned_int %19 (const unsigned_int 1))) (let %21 bool (eq unsigned_int %20 (const unsigned_int 0))) (if %21 (then (let %24 int (load int $"i"))' \
   && echo "$ru" | grep -qF '(if %5 (then) (else (break))) (let %6 int (load int $"i"))' \
   && echo "$ru" | grep -qF '(store int $"i" %40)) (step)))' \
   && [ "$(echo "$ru" | grep -o '(index %0 ' | wc -l)" = 3 ] \
   && echo "$uu" | grep -qF '(if %4 (then) (else (break))) (let %11 unsigned_int (wadd unsigned_int %3 (const unsigned_int 64))) (let %12 unsigned_int %11) (let %13 bool (lt.u unsigned_int %12 %1)) (if %13 (then' \
   && echo "$uu" | grep -qF '(store unsigned_int $"i" %25) (break)))) (step))' \
   && [ "$(echo "$uu" | grep -o '(index %0 ' | wc -l)" = 3 ] \
   && [ "$(us_fn bound_written "$out/ru.ir" | grep -o '(index %0 ' | wc -l)" = 1 ] \
   && [ "$(us_fn warp_op "$out/ru.ir" | grep -o '(index %0 ' | wc -l)" = 1 ] \
   && [ "$(us_fn nested "$out/ru.ir" | grep -o '(index %0 ' | wc -l)" = 3 ] \
   && [ "$(us_fn nested "$out/ru.ir" | grep -o '(loop' | wc -l)" = 2 ] \
   && [ "$(us_fn marked "$out/ru.ir" | grep -o '(loop' | wc -l)" = 1 ] \
   && [ "$(grep -o '(index %0 ' "$out/ru_host.ir" | wc -l)" = 6 ]; then
  echo "runtime unroll: ok"; else echo "runtime unroll: FAIL"; fail=1; fi
# scripts/pathb-ir-opt-par.rb --jobs=N (default 4): the functions are shared out among forked workers, and the result is
# pathb-ir-opt.rb's serial pass, byte for byte.
for f in helper.ir unroll.ir kernel_roots.ir; do
  "${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --inline --sroa "$f" > "$out/jobs1.ir" || fail=1
  "${RUBY:-ruby}" "$root/scripts/pathb-ir-opt-par.rb" --inline --sroa --jobs=3 "$f" > "$out/jobs3.ir" || fail=1
  if cmp -s "$out/jobs1.ir" "$out/jobs3.ir"; then echo "forked sroa $f: ok"; else echo "forked sroa $f: FAIL"; fail=1; fi
done
# The CUDA driver's options (scripts/nfcxx-cuda-device.rb): the workers also unswitch after the scalar replacement, and with
# PATHB_IR_OPT_FORK_MIN=0 the names of the pruning and the facts of the inliner's rounds come from workers too (forked
# only for a large module otherwise). Each is the serial pass, byte for byte.
for f in helper.ir unroll.ir kernel_roots.ir slot_arg.ir unswitch.ir tiers.ir; do
  roots=()
  [ "$f" = kernel_roots.ir ] && roots=(--kernel-roots=kernel_roots.kernels)
  "${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" --inline --sroa --device-module --unswitch "${roots[@]}" --report "$f" \
    > "$out/dev1.ir" 2> "$out/dev1.err" || fail=1
  PATHB_IR_OPT_FORK_MIN=0 "${RUBY:-ruby}" "$root/scripts/pathb-ir-opt-par.rb" --inline --sroa --device-module --unswitch \
    "${roots[@]}" --report --jobs=3 "$f" > "$out/dev3.ir" 2> "$out/dev3.err" || fail=1
  # the report lines of the passes (not the workers' scalar replacement notes, which come in their own order)
  if cmp -s "$out/dev1.ir" "$out/dev3.ir" &&
     diff <(grep -E 'inlined|refused|unswitched|kept' "$out/dev1.err") <(grep -E 'inlined|refused|unswitched|kept' "$out/dev3.err") >/dev/null; then
    echo "forked device passes $f: ok"; else echo "forked device passes $f: FAIL"; fail=1; fi
done
# A policy per call (--inline-policy, docs/notes/pathb-ir-passes.md, "A policy per call"): the caps stop deciding, the policy does.
# tiers.ir has "first" calling a 100-op callee and "second" a 25-op one. never keeps both calls, always inlines both; a hard limit
# (--policy-max-growth) stops the second after the first has grown the module; --inline-trace prints each decision and
# --inline-decisions replaces one; a network file decides from the features (inline iff the callee costs under about 60).
opt() { "${RUBY:-ruby}" "$root/scripts/pathb-ir-opt.rb" "$@"; }
opt --inline --inline-policy=never tiers.ir > "$out/pol_never.ir" || fail=1
opt --inline --inline-policy=always tiers.ir > "$out/pol_always.ir" || fail=1
if grep -q '(call int &"big"' "$out/pol_never.ir" && grep -q '(call int &"mid"' "$out/pol_never.ir" \
   && ! grep -q '(call int &"big"' "$out/pol_always.ir" && ! grep -q '(call int &"mid"' "$out/pol_always.ir"; then
  echo "policy never/always: ok"; else echo "policy never/always: FAIL"; fail=1; fi
opt --inline --inline-policy=always --policy-max-growth=1.05 tiers.ir > "$out/pol_cap.ir" || fail=1
if ! grep -q '(call int &"big"' "$out/pol_cap.ir" && grep -q '(call int &"mid"' "$out/pol_cap.ir"; then
  echo "policy hard growth limit: ok"; else echo "policy hard growth limit: FAIL"; fail=1; fi
opt --inline --inline-policy=always --inline-trace tiers.ir 2> "$out/pol_trace.txt" > /dev/null || fail=1
if [ "$(grep -c '^inline-trace' "$out/pol_trace.txt")" = 2 ] && grep -q $'^inline-trace\t0:first>big#1\t1\t' "$out/pol_trace.txt" \
   && [ "$(head -1 "$out/pol_trace.txt" | cut -f4 | tr ',' '\n' | wc -l)" = 11 ]; then
  echo "policy trace: ok"; else echo "policy trace: FAIL"; fail=1; fi
printf '0:second>mid#1\t0\n' > "$out/force.txt"
opt --inline --inline-policy=always --inline-decisions="$out/force.txt" tiers.ir > "$out/pol_force.ir" || fail=1
if ! grep -q '(call int &"big"' "$out/pol_force.ir" && grep -q '(call int &"mid"' "$out/pol_force.ir"; then
  echo "policy decisions file: ok"; else echo "policy decisions file: FAIL"; fail=1; fi
# a network: hidden unit 0 is tanh(19.69 - 40 x0) with x0 the callee's log-scaled cost (0.39 for the 25-op callee, 0.55 for the 100-op
# one); inline iff w2 . h + b2 favours it
ruby -e 'z = ->(n) { Array.new(n, 0).join(" ") }
  puts "11 2 2"
  puts ([-40] + Array.new(10, 0)).join(" ") + " " + z[11]            # w1: row 0 reads x0, row 1 nothing
  puts "19.69 0"                                                      # b1
  puts "-10 0  10 0"                                                  # w2: action 0 (keep) -10 h0, action 1 (inline) +10 h0
  puts "0 0"' > "$out/net.txt"
opt --inline --inline-policy="$out/net.txt" tiers.ir > "$out/pol_net.ir" || fail=1
if ! grep -q '(call int &"mid"' "$out/pol_net.ir" && grep -q '(call int &"big"' "$out/pol_net.ir"; then
  echo "policy network: ok"; else echo "policy network: FAIL"; fail=1; fi
# the default heuristic's own decisions, traced: both callees are refused at the first tier, the 25-op one is taken at the second
opt --inline --inline-trace tiers.ir 2> "$out/cap_trace.txt" > "$out/cap_out.ir" || fail=1
if diff -q <(opt --inline tiers.ir) "$out/cap_out.ir" > /dev/null && cut -f2,3 "$out/cap_trace.txt" | grep -qx $'cap40:0:second>mid#1\t1' \
   && cut -f2,3 "$out/cap_trace.txt" | grep -qx $'cap16:0:second>mid#1\t0'; then
  echo "default heuristic trace: ok"; else echo "default heuristic trace: FAIL"; fail=1; fi
# --big-caller=N: a caller over N nodes takes only tiny callees (here every caller is over it); without it both are inlined
opt --inline --big-caller=1 --report tiers.ir > "$out/bigc.ir" 2> "$out/bigc.err" || fail=1
opt --inline tiers.ir > "$out/bigc0.ir" || fail=1
if grep -q '(call int &"mid"' "$out/bigc.ir" && grep -q 'caller over --big-caller' "$out/bigc.err" && ! grep -q '(call int &"mid"' "$out/bigc0.ir"; then
  echo "big caller: ok"; else echo "big caller: FAIL"; fail=1; fi
# --drop-imported=FILE (-flto=thin): the named copies are inlined after the unit's own calls, and are gone after the pass
printf 'mid\n' > "$out/imported.txt"
opt --inline --drop-imported="$out/imported.txt" --report tiers.ir > "$out/imp.ir" 2> "$out/imp.err" || fail=1
if ! grep -q '(function "mid"' "$out/imp.ir" && ! grep -q '(call int &"mid"' "$out/imp.ir" && grep -q "another unit's: after the unit's own calls" "$out/imp.err" &&
   grep -q '(function "big"' "$out/imp.ir"; then
  echo "imported copies: ok"; else echo "imported copies: FAIL"; fail=1; fi
# --unit-budgets=FILE (-flto's merged module): the calls inside a unit first, and each unit has the growth budget of its own
# functions. mid is the unit of big here and first, second are another's: with a budget that lets nothing grow, a call that
# crosses units is refused for the unit's budget
printf '0\tmid\n0\tbig\n1\tfirst\n1\tsecond\n' > "$out/units.txt"
opt --inline --unit-budgets="$out/units.txt" --report tiers.ir > "$out/ub.ir" 2> "$out/ub.err" || fail=1
opt --inline --unit-budgets="$out/units.txt" --max-growth=0.5 --report tiers.ir > "$out/ub0.ir" 2> "$out/ub0.err" || fail=1
if grep -q "another unit's: after the unit's own calls" "$out/ub.err" && ! grep -q '(call int &"mid"' "$out/ub.ir" &&
   grep -q '(call int &"mid"' "$out/ub0.ir" && grep -q 'module over --max-growth' "$out/ub0.err"; then
  echo "unit budgets: ok"; else echo "unit budgets: FAIL"; fail=1; fi
# ... and without the inliner they just go (a call of one is a call of the other unit's definition)
opt --drop-imported="$out/imported.txt" tiers.ir > "$out/imp0.ir" || fail=1
if ! grep -q '(function "mid"' "$out/imp0.ir" && grep -q '(call int &"mid"' "$out/imp0.ir"; then
  echo "imported copies, no inliner: ok"; else echo "imported copies, no inliner: FAIL"; fail=1; fi

# the same answers and the same trace on mruby (when its test build is there: scripts/setup-mruby.sh)
mrb=${MRB:-$root/build/mruby-tool/bin/mruby}
if [ -x "$mrb" ]; then
  "$mrb" "$root/scripts/pathb-ir-opt.rb" --inline --inline-policy="$out/net.txt" --inline-trace tiers.ir > "$out/pol_net_mrb.ir" 2> "$out/pol_net_mrb.txt" || fail=1
  opt --inline --inline-policy="$out/net.txt" --inline-trace tiers.ir > /dev/null 2> "$out/pol_net_rb.txt"
  if cmp -s "$out/pol_net.ir" "$out/pol_net_mrb.ir" && cmp -s "$out/pol_net_rb.txt" "$out/pol_net_mrb.txt"; then
    echo "policy on mruby: ok"; else echo "policy on mruby: FAIL"; fail=1; fi
else
  echo "policy on mruby: SKIP (no $mrb)"
fi

exit $fail
