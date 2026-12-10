#!/usr/bin/env bash
# Path B stage 2 regression: lower each tests/cases/*.cpp to the mid-level IR (scripts/pathb-dump.rb --ir) and diff
# the text against the golden tests/pathb-ir/<name>.ir. `tests/pathb-ir/run.sh --update` rewrites the goldens after
# an intended change. The run also reports coverage: how many IL node kinds were lowered and how many were not
# (NFCXX_PATHB_STATS=1 counts them in the back end). Needs a harness built by scripts/setup-pathb.sh: set
# PATHB_CPFE (and PATHB_BASE) to a scratch build, or use build/pathb.
cd "$(dirname "$0")/../.."
update=0; [ "${1:-}" = --update ] && update=1
# A byval parameter carries its size and alignment (be/nfcxx_ir.c): the goldens keep the form without them, as for copy.
# The copy form ends with the aggregate's alignment (the IR's last item, be/nfcxx_ir.c ir_copy). The goldens keep the
# form without it: the alignment is checked by the emitter (tests/gpu), and the goldens stay the text the CI front end
# produces, so a golden does not depend on the local toolchain's headers beyond what the golden already records.
ir_norm() { sed -E -e 's/\(copy ([0-9]+) ([^ ()]+) ([^ ()]+) [0-9]+\)/(copy \1 \2 \3)/g' -e 's/\(byval (\(struct "[^"]*"\)|[a-z_ ]+) [0-9]+ [0-9]+\)/(byval \1)/g' "$1"; }
# No automatic build: a missing harness is an error, so a worktree never rebuilds the shared build/ directory.
cpfe=${PATHB_CPFE:-build/pathb/cmake/bin/cpfe}
[ -x "$cpfe" ] || { echo "run.sh: no harness at $cpfe; set PATHB_CPFE (see docs/notes/pathb-stage2.md)" >&2; exit 2; }
# The goldens are the output of a harness with exception tables (the default, cmake/bin/eh-tables beside its cpfe). A
# PATHB_EH=frames harness (the supported fallback, docs/notes/pathb-zero-cost-eh.md) lowers EH differently: its differences
# from the goldens are reported as skips, the other checks still run, and --update is refused (it would write frames output).
frames=0; [ -f "$(dirname "$cpfe")/eh-tables" ] || frames=1
if [ $frames = 1 ] && [ $update = 1 ]; then
  echo "run.sh: --update with a PATHB_EH=frames harness ($cpfe): the goldens are the tables harness's output" >&2; exit 2
fi
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
# Vector operations call helpers compiled by GNU C++ (docs/notes/pathb-vectors.md): the IR names them, and their list goes
# to a scratch file here (scripts/pathb-cc.rb compiles it), so a golden shows the calls and not a gap.
export NFCXX_IR_VEC_HELPERS="$tmp/vec-helpers"
fail=0; gaps=0; fskip=0
# a golden that differs: a failure, or with a frames harness a skip
golden_diff() { # NAME DIFF
  if [ $frames = 1 ]; then echo "SKIP $1 (frames harness: the golden is the tables harness's output)"; fskip=$((fskip + 1))
  else echo "DIFF $1"; head -40 "$2"; fail=1; fi
}
# The probes of tests/pathb-qbe/cases that exercise the lowering itself (continue, bool loads, setjmp, unreachable
# code, EH thunks, volatile accesses, thread-local objects) have goldens here too, so a change in the IR text shows up as a diff.
probes="tests/pathb-qbe/cases/continue.cpp tests/pathb-qbe/cases/bool_load.cpp tests/pathb-qbe/cases/setjmp.cpp tests/pathb-qbe/cases/reachability.cpp tests/pathb-qbe/cases/eh_thunk.cpp tests/pathb-qbe/cases/volatile.cpp tests/pathb-qbe/cases/tls.cpp tests/pathb-qbe/cases/bitfield_vol.cpp"
# Dynamic initialization (global constructors, local statics, constructor/destructor attributes, new/delete).
probes="$probes tests/pathb-qbe/cases/dyn_global.cpp tests/pathb-qbe/cases/dyn_local_static.cpp tests/pathb-qbe/cases/dyn_ctor_attr.cpp tests/pathb-qbe/cases/dyn_ctor_members.cpp tests/pathb-qbe/cases/dyn_new_delete.cpp tests/pathb-qbe/cases/dyn_global_forms.cpp tests/pathb-qbe/cases/dyn_init_forms.cpp"
probes="$probes tests/pathb-qbe/cases/tls_dyn.cpp tests/pathb-qbe/cases/tls_dyn_forms.cpp"   # thread_local with dynamic initialization (_ZTW wrappers, _ZTH, __tls_init)
probes="$probes tests/pathb-qbe/cases/bitfield.cpp tests/pathb-qbe/cases/bitfield2.cpp tests/pathb-qbe/cases/vla.cpp tests/pathb-qbe/cases/stmtexpr.cpp tests/pathb-qbe/cases/base_null.cpp tests/pathb-qbe/cases/vararg_def.cpp tests/pathb-qbe/cases/abi_struct.cpp"   # bit-fields, VLAs, statement expressions
# Union aggregate constants, bit-fields in unions, class statement-expression results, VLA scope exit, asm barriers, weak declarations.
# Extended asm idioms (fences, rdtsc, operand passthrough), __builtin_object_size, alias/weakref attributes, VLA bounds.
probes="$probes tests/pathb-qbe/cases/asm_ext.cpp tests/pathb-qbe/cases/builtin_objsize.cpp tests/pathb-qbe/cases/alias_attr.cpp tests/pathb-qbe/cases/alias_static.cpp tests/pathb-qbe/cases/vla_bounds.cpp tests/pathb-qbe/traps/builtin_trap.cpp tests/pathb-qbe/traps/asm_ud2.cpp tests/pathb-qbe/traps/vla_index.cpp"
probes="$probes tests/pathb-qbe/cases/longdouble_ir.cpp tests/pathb-qbe/cases/agg_union.cpp tests/pathb-qbe/cases/bitfield_union.cpp tests/pathb-qbe/cases/stmtexpr_class.cpp tests/pathb-qbe/cases/vla_scope.cpp tests/pathb-qbe/cases/asm_barrier.cpp tests/pathb-qbe/cases/weak_decl.cpp"
# Member sizes of a global structure (TYPE 1), a weakref without a target and an ifunc, pointers to long double functions (the
# C-convention address and the indirect call thunk), structs of one long double (class X87).
probes="$probes tests/pathb-qbe/cases/builtin_objsize_global.cpp tests/pathb-qbe/cases/alias_weakref_ifunc.cpp tests/pathb-qbe/cases/ldr_ptr_ir.cpp tests/pathb-qbe/cases/x87_struct.cpp"
for f in tests/cases/*.cpp $probes; do
  case $(basename "$f") in qbe_*) continue ;; esac   # production-path only (system headers, GNU forms): outside Path B
  n=$(basename "$f" .cpp)
  # the case's own driver flags (tests/run.sh's // NFCXX-FLAGS:), which pathb-dump.rb takes too (-std=, -freflection, ...)
  flags=$(sed -n 's,^// NFCXX-FLAGS: *,,p' "$f" | head -1)
  # shellcheck disable=SC2086
  if ! NFCXX_PATHB_STATS=1 scripts/pathb-dump.rb --ir $flags "$f" > "$tmp/$n.ir" 2> "$tmp/$n.err"; then
    echo "FAIL (front end) $f"; grep -v '^ir-stat' "$tmp/$n.err" | head -5; fail=1; continue
  fi
  if ! head -1 "$tmp/$n.ir" | grep -q '^(ir-module '; then
    echo "FAIL harness $cpfe has no IR back end (no (ir-module) output); build it with scripts/setup-pathb.sh"; exit 2
  fi
  g=$(grep -c '(unsupported' "$tmp/$n.ir" || true); gaps=$((gaps + g))
  if [ $update = 1 ]; then ir_norm "$tmp/$n.ir" > "tests/pathb-ir/$n.ir"; echo "wrote tests/pathb-ir/$n.ir"; continue; fi
  if diff -u <(ir_norm "tests/pathb-ir/$n.ir") <(ir_norm "$tmp/$n.ir") > "$tmp/$n.diff"; then
    echo "ok   $f"
  else
    golden_diff "$f" "$tmp/$n.diff"
  fi
done
# Gap probe: tests/pathb-ir/gaps.cpp uses constructs the lowering handled late (VLA, statement
# expressions, bit-fields, inline asm) and must lower all of them. Its golden has no (unsupported ...) marker; the count must match.
gap_expected=0   # inline asm is an (asm-block ...) now; VLAs, statement expressions and bit-fields are lowered
if ! NFCXX_PATHB_STATS=1 scripts/pathb-dump.rb --ir tests/pathb-ir/gaps.cpp > "$tmp/gaps.ir" 2> "$tmp/gaps.err"; then
  echo "FAIL (front end) tests/pathb-ir/gaps.cpp"; fail=1
else
  g=$(grep -c '(unsupported' "$tmp/gaps.ir" || true)
  if [ $update = 1 ]; then cp "$tmp/gaps.ir" tests/pathb-ir/gaps.ir; echo "wrote tests/pathb-ir/gaps.ir"
  elif diff -u tests/pathb-ir/gaps.ir "$tmp/gaps.ir" > "$tmp/gaps.diff"; then
    if [ "$g" = "$gap_expected" ]; then echo "ok   tests/pathb-ir/gaps.cpp ($g unsupported markers)"
    else echo "FAIL tests/pathb-ir/gaps.cpp: $g unsupported markers, expected $gap_expected"; fail=1; fi
  else
    golden_diff tests/pathb-ir/gaps.cpp "$tmp/gaps.diff"
  fi
fi
# Built-ins and va_arg lowered without a library call (va_arg of long double is a helper call), and the inline asm cases the emitter must refuse by name.
# Each has a golden; the emitter (scripts/pathb-qbe-emit.rb through scripts/mrb.rb) must accept or refuse the IR as stated:
#   builtins, vaarg_agg, vaarg_ld: accepted (exit 0)    asm_refuse: refused (exit 3) with the text shown (the asm-block statement)
mrb=scripts/mrb.rb
for spec in "builtins:0:" "vaarg_agg:0:" "vaarg_ld:0:" "asm_refuse:3:refused: statement (asm-block"; do
  n=${spec%%:*}; rest=${spec#*:}; want_rc=${rest%%:*}; want_msg=${rest#*:}
  f=tests/pathb-ir/$n.cpp
  if ! scripts/pathb-dump.rb --ir "$f" > "$tmp/$n.ir" 2> "$tmp/$n.err"; then echo "FAIL (front end) $f"; head -5 "$tmp/$n.err"; fail=1; continue; fi
  if [ $update = 1 ]; then ir_norm "$tmp/$n.ir" > "tests/pathb-ir/$n.ir"; echo "wrote tests/pathb-ir/$n.ir"; continue; fi
  if diff -u <(ir_norm "tests/pathb-ir/$n.ir") <(ir_norm "$tmp/$n.ir") > "$tmp/$n.diff"; then echo "ok   $f"; else golden_diff "$f" "$tmp/$n.diff"; [ $frames = 1 ] || continue; fi
  "$mrb" scripts/pathb-qbe-emit.rb "$tmp/$n.ir" > /dev/null 2> "$tmp/$n.emit"; rc=$?
  if [ "$rc" != "$want_rc" ]; then echo "FAIL $f: emitter exit $rc, expected $want_rc: $(head -1 "$tmp/$n.emit")"; fail=1
  elif [ -n "$want_msg" ] && ! grep -qF -- "$want_msg" "$tmp/$n.emit"; then echo "FAIL $f: emitter message lacks '$want_msg': $(head -1 "$tmp/$n.emit")"; fail=1
  else echo "ok   $f (emitter exit $rc${want_msg:+, refused with '$want_msg'})"; fi
done
# asm_refuse: the register clobber stays an unsupported marker (asm-clobbers); cpuid and lock; incl are (asm-block ...); mfence is a (fence); pause, rep nop are lowered
if [ $update = 0 ]; then
  g=$(grep -c '(unsupported stmt' "tests/pathb-ir/asm_refuse.ir" || true)
  [ "$g" = 1 ] && echo "ok   tests/pathb-ir/asm_refuse.cpp ($g unsupported asm marker)" || { echo "FAIL tests/pathb-ir/asm_refuse.cpp: $g unsupported markers, expected 1"; fail=1; }
fi
# Borrow facts (tier 0 of docs/notes/borrowck-plan.md, section 1.3): tests/pathb-ir/borrow/*.cpp are printed with
# NFCXX_PATHB_BORROW=1 and compared with the golden of the same name. The flag only adds (decl ...), (scope-end ...),
# (rref-arg ...), (drop-obligation ...), (drop-live ...), (drop-state ...) forms and one top-level (borrow-layout ...) line
# per struct, so with those removed the output must equal the default output (checked for each program).
for f in tests/pathb-ir/borrow/*.cpp; do
  n=$(basename "$f" .cpp)
  if ! NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir "$f" > "$tmp/borrow_$n.ir" 2> "$tmp/borrow_$n.err"; then
    echo "FAIL (front end) $f"; head -5 "$tmp/borrow_$n.err"; fail=1; continue
  fi
  if [ $update = 1 ]; then ir_norm "$tmp/borrow_$n.ir" > "tests/pathb-ir/borrow/$n.ir"; echo "wrote tests/pathb-ir/borrow/$n.ir"; continue; fi
  if diff -u <(ir_norm "tests/pathb-ir/borrow/$n.ir") <(ir_norm "$tmp/borrow_$n.ir") > "$tmp/borrow_$n.diff"; then echo "ok   $f (NFCXX_PATHB_BORROW=1)"
  else golden_diff "$f (NFCXX_PATHB_BORROW=1)" "$tmp/borrow_$n.diff"; fi
  scripts/pathb-dump.rb --ir "$f" > "$tmp/default_$n.ir" 2>/dev/null
  if perl -0pe 's/\s*\((decl|scope-end|rref-arg|drop-obligation|drop-live|drop-state) [^()\n]*\)//g; s/^\(borrow-layout [^\n]*\n//mg' "$tmp/borrow_$n.ir" | cmp -s - "$tmp/default_$n.ir"; then
    echo "ok   $f (without the fact forms: the default output)"
  else echo "FAIL $f: the flag changes more than the fact forms"; fail=1; fi
done
# Signed arithmetic marked as not overflowing (pathb-dump --nsw, the CUDA device pass's IR; docs/notes/pathb-stage2.md 4e):
# tests/pathb-ir/nsw/*.cpp are printed with --nsw and compared with the golden of the same name, whose comments say which
# operations are marked. The flag only renames wadd, wsub, wmul to nadd, nsub, nmul, so with the names put back the output
# must equal the default output.
for f in tests/pathb-ir/nsw/*.cpp; do
  n=$(basename "$f" .cpp)
  if ! scripts/pathb-dump.rb --ir --nsw "$f" > "$tmp/nsw_$n.ir" 2> "$tmp/nsw_$n.err"; then
    echo "FAIL (front end) $f"; head -5 "$tmp/nsw_$n.err"; fail=1; continue
  fi
  if [ $update = 1 ]; then ir_norm "$tmp/nsw_$n.ir" > "tests/pathb-ir/nsw/$n.ir"; echo "wrote tests/pathb-ir/nsw/$n.ir"; continue; fi
  if diff -u <(ir_norm "tests/pathb-ir/nsw/$n.ir") <(ir_norm "$tmp/nsw_$n.ir") > "$tmp/nsw_$n.diff"; then echo "ok   $f (--nsw)"
  else golden_diff "$f (--nsw)" "$tmp/nsw_$n.diff"; fi
  scripts/pathb-dump.rb --ir "$f" > "$tmp/nsw_default_$n.ir" 2>/dev/null
  if sed -E 's/\(n(add|sub|mul) /(w\1 /g' "$tmp/nsw_$n.ir" | cmp -s - "$tmp/nsw_default_$n.ir" && ! grep -qE '\(n(add|sub|mul) ' "$tmp/nsw_default_$n.ir"; then
    echo "ok   $f (the marks renamed back: the default output)"
  else echo "FAIL $f: --nsw changes more than the names of the marked operations"; fail=1; fi
done
# A failed write of the IR (a buffer that cannot grow under a memory cap, a full disk) is an error: the IR would be cut
# short, and an exit status of 0 with a short IR only fails later, in its reader (llama.cpp's ggml-cuda.cu at 8 GB).
if [ $update = 0 ] && [ -w /dev/full ]; then
  if scripts/pathb-dump.rb --ir tests/cases/constexpr_static.cpp > /dev/full 2> "$tmp/full.err"; then
    echo "FAIL the IR written to /dev/full: exit status 0"; fail=1
  elif grep -q 'writing the IR failed' "$tmp/full.err"; then echo "ok   the IR written to /dev/full is an error"
  else echo "FAIL the IR written to /dev/full: not the write error"; head -3 "$tmp/full.err"; fail=1; fi
fi
# Coverage: sum the per-kind counts of tests/cases (the gap probe is reported above, not here). A kind with a nonzero unsupported count is a gap.
for f in tests/cases/*.cpp; do case $(basename "$f") in qbe_*) continue ;; esac; cat "$tmp/$(basename "$f" .cpp).err"; done 2>/dev/null | awk '
  $1 == "ir-stat" && $2 != "total" {
    key = $2 " " $3; ok[key] += $5; gap[key] += $7; if (!(key in seen)) { seen[key] = 1; order[++n] = key }
  }
  END {
    kinds = 0; lowered_kinds = 0; gap_kinds = 0; tot_ok = 0; tot_gap = 0;
    for (i = 1; i <= n; i++) {
      k = order[i]; kinds++; tot_ok += ok[k]; tot_gap += gap[k];
      if (gap[k] > 0) { gap_kinds++; printf "coverage gap: %-22s lowered %d unsupported %d\n", k, ok[k], gap[k] }
      else lowered_kinds++;
    }
    printf "coverage: %d node kinds seen, %d lowered with no gap, %d with unsupported nodes\n", kinds, lowered_kinds, gap_kinds;
    printf "coverage: %d node occurrences lowered, %d unsupported\n", tot_ok, tot_gap;
  }'
echo "unsupported IR nodes across tests/cases: $gaps"
[ $fskip = 0 ] || echo "skipped $fskip golden comparisons: $cpfe is a PATHB_EH=frames harness"
exit $fail
