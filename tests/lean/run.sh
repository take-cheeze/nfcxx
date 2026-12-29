#!/usr/bin/env bash
# Lean side of the Path B IR (lean/): build nfcxx_ir and run it over the IR goldens.
# Every golden must pass `check`; each file in lean/tests/bad must be refused.
# Needs Lean 4 with lake (elan): without it the run is skipped, not failed.
cd "$(dirname "$0")/../../lean" || exit 2
if ! command -v lake >/dev/null 2>&1; then
  echo "SKIP tests/lean: lake (Lean 4, via elan) is not installed"
  exit 0
fi
lake build nfcxx_ir || { echo "FAIL tests/lean: build"; exit 1; }
# The speculation model (NfcxxIR/Speculation.lean): its theorems and worked examples are checked by the build.
lake build NfcxxIR || { echo "FAIL tests/lean: speculation model does not check"; exit 1; }
echo "ok: the speculation model (NfcxxIR/Speculation.lean) checks: guard soundness, equivalence, never stuck"
fail=0
# The integer operators against the C++ draft (NfcxxIR/CxxInt.lean): the theorems are checked by the same build, and
# none of them may rest on sorry or an axiom of its own.
if grep -nE '\b(sorry|axiom|native_decide)\b' NfcxxIR/CxxInt.lean; then echo "FAIL tests/lean: CxxInt.lean is not fully proved"; fail=1; fi
echo "ok: the integer operators agree with the C++ draft (NfcxxIR/CxxInt.lean): conversion, + - *, / %, shifts, unary, bitwise"
exe=.lake/build/bin/nfcxx_ir
if ! "$exe" check ../tests/pathb-ir/*.ir > /dev/null; then
  echo "FAIL tests/lean: goldens in tests/pathb-ir"; fail=1
else
  echo "ok: $(ls ../tests/pathb-ir/*.ir | wc -l) goldens parse and round-trip"
if ! "$exe" roundtrip ../tests/pathb-ir/*.ir > /dev/null; then
  echo "FAIL tests/lean: typed AST does not round-trip the goldens"; fail=1
else
  echo "ok: $(ls ../tests/pathb-ir/*.ir | wc -l) goldens decode to the typed AST and print back unchanged"
fi
fi
for f in tests/bad/*.ir; do
  if "$exe" check "$f" 2>/dev/null; then echo "FAIL tests/lean: $f was accepted"; fail=1; fi
done
echo "ok: $(ls tests/bad/*.ir | wc -l) malformed inputs refused"
# The semantics (NfcxxIR/Semantics.lean) on hand-written functions with known answers.
expect() {
  local file=$1 want=$2 got
  got=$("$exe" run "$file" main 2>&1)
  if [ "$got" != "$want" ]; then echo "FAIL tests/lean: $file: got '$got', want '$want'"; fail=1; fi
}
expect tests/sem/sum_loop.ir "value 55"
expect tests/sem/wrap_add.ir "value -2147483648"
expect tests/sem/div_zero.ir "trap: division by zero"
# cneg is a checked form for signed types: the smallest value traps, and an unsigned type is stuck (-a is not a value of it)
expect tests/sem/cneg_min.ir "trap: negation overflow"
expect tests/sem/cneg_unsigned.ir "stuck: cneg on the unsigned type unsigned_int: the checked forms are for signed types"
expect tests/sem/slot_store.ir "value 42"
expect tests/sem/slot_uninit.ir "stuck: slot \$\"x\" is read before it is written"
expect tests/sem/float_add.ir "stuck: constant of type double is not an integer literal: 1.5"
# switch: fall-through, break, default, no match, and a break inside a loop inside an arm (1011, then +7)
expect tests/sem/switch.ir "value 1018"
expect tests/sem/switch_nested.ir "stuck: a case label nested inside a statement of a switch body is not modelled"
expect tests/sem/bitcast.ir "value 4294967295"
expect tests/sem/bitcast_width.ir "stuck: bitcast between integer types of different widths (64 and 32 bits)"
expect tests/sem/eval.ir "value 5"
expect tests/sem/eval_trap.ir "trap: division by zero"
expect tests/sem/eval_call.ir "stuck: call of external function f is not modelled"
# calls within the module: arguments bound to the parameters, a fresh environment per callee, recursion (5! = 120)
expect tests/sem/call_double.ir "value 15"
expect tests/sem/call_recursive.ir "value 120"
expect tests/sem/call_external.ir "stuck: call of external function missing_fn is not modelled"
expect tests/sem/call_arity.ir "stuck: call of one with 2 arguments, but it has 1 parameter(s)"
expect tests/sem/call_unbounded.ir "stuck: out of fuel: the calls are nested too deeply"
# block pointers into slots: offset, load and store through them (4 + 42 + 3 = 49 for the array), the byte order
# (the byte at offset 1 of 0x01020304 is 3), and the traps: null, and reaching past the end of the block
# (an offset to one past the end is allowed, a load there is not); a pointer stored as a value is stuck, and so is a
# global the module does not declare (ptr_global.ir declares none)
expect tests/sem/ptr_offset.ir "value 49"
expect tests/sem/ptr_bytes.ir "value 3"
expect tests/sem/ptr_null.ir "trap: null dereference"
expect tests/sem/ptr_oob.ir "trap: pointer out of bounds"
expect tests/sem/ptr_load_oob.ir "trap: pointer out of bounds"
expect tests/sem/ptr_global.ir "stuck: global @\"g\" has no (global ...) form in the module: (data ...) forms are not modelled"
expect tests/sem/ptr_store_value.ir "stuck: store of a pointer value is not modelled"
# globals as blocks: a global with an initializer reads back its initial value (42); a store to it then a load (40 + 2);
# a pointer to it stored in a slot and loaded back reads it (42); a store in a callee is seen by its caller (7); an extern
# global (no definition in the module) is stuck on its address; a global whose initializer writes no integer bytes
# is read before it is written; a pointer to a slot may not be stored in a global
expect tests/sem/global_value.ir "value 42"
expect tests/sem/global_store.ir "value 42"
expect tests/sem/global_ptr_slot.ir "value 42"
expect tests/sem/global_call.ir "value 7"
expect tests/sem/global_extern.ir "stuck: global @\"e\" is extern: its contents are not in the module, so it is not modelled"
expect tests/sem/global_uninit.ir "stuck: global @\"b\" is read before it is written"
expect tests/sem/global_slot_ptr.ir "stuck: a pointer to a slot stored in a global is not modelled (a slot is local to its frame)"
# an offset into a global, and a memmove copy inside it: the array (5, 6) becomes (6, 6), so 6 + 6 = 12; a copy of an
# unwritten slot over an initialised global makes the global's bytes unwritten again (not back to their initial value)
expect tests/sem/global_copy.ir "value 12"
expect tests/sem/global_copy_unwritten.ir "stuck: global @\"u\" is read before it is written"
# pointers stored in memory (8 bytes, the module's pointer size): a pointer to x stored in p and loaded back through
# p reads x (42); a null pointer round-trips (its load through p is the null trap); an integer store over a stored
# pointer's byte invalidates it, so loading the pointer is stuck; a load of 8 integer bytes over a stored pointer is stuck
expect tests/sem/ptr_store_load.ir "value 42"
expect tests/sem/ptr_null_store.ir "trap: null dereference"
expect tests/sem/ptr_overwrite.ir "stuck: a stored pointer was overwritten in part by an integer, so these bytes no longer hold it"
expect tests/sem/ptr_partial_load.ir "stuck: pointer bytes read at a different width are not modelled"
# aggregate copy between slots (a 4-byte int read back: 1234567); an overlapping copy inside one array is memmove
# (bytes 0 to 7 to offset 4: the array becomes 1, 1, 2, 4, so 1 * 100 + 2 * 10 + 4 = 124); pointer equality of two
# offsets into one slot (equal offsets: true, different: false, so 1 * 10 + 0 = 10); a copy through a null pointer
expect tests/sem/copy_slot.ir "value 1234567"
expect tests/sem/copy_overlap.ir "value 124"
expect tests/sem/ptr_eq.ir "value 10"
expect tests/sem/copy_null.ir "trap: null dereference"
echo "ok: the semantics gives the expected outcome for the IR functions in tests/sem"
# The verified reordering validator (NfcxxIR/Poly.lean, docs/notes/uop-validate.md) on instance traces of uopgen
# (scripts/uopgen/uopgen.rb --validate --trace): a tiled program is valid; the same with its first instance moved last,
# or with an instance left out, is not.
if ! "$exe" poly tests/poly/tile2.txt > /dev/null; then echo "FAIL tests/lean: poly tests/poly/tile2.txt"; fail=1; fi
for f in tests/poly/bad-*.txt; do
  if "$exe" poly "$f" 2>/dev/null; then echo "FAIL tests/lean: poly accepted $f"; fail=1; fi
done
echo "ok: the reordering validator accepts a tiled program's trace and refuses $(ls tests/poly/bad-*.txt | wc -l) broken ones"
exit $fail
