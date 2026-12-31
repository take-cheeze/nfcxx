#!/usr/bin/env bash
# -fborrowck (the driver's flag; scripts/pathb-cc.rb --borrow-gate, docs/notes/pathb-borrowck.md, "Driver").
# The checker runs before each Path B compile and ends the build on a lifetime error; a refused construct is a note,
# and the program is built unchecked. A C++ source built without the flag is checked as with -fborrowck=warn.
# The compile cache keeps checked objects apart.
set -euo pipefail
cd "$(dirname "$0")/../.."
nfcxx=./nfcxx
tmp=$(mktemp -d)
export XDG_CACHE_HOME="$tmp/xdg" # no result kept by an earlier run of the suite, or by the user's builds, answers a check here
trap 'rm -rf "$tmp"' EXIT
cases=tests/borrowck/cases
fail=0
ok() { echo "ok   $1"; }
bad() { echo "FAIL $1"; fail=1; }

# 1. A clean program builds with the flag and runs.
if $nfcxx -fborrowck "$cases/ok.cpp" -o "$tmp/ok" 2>"$tmp/err" && "$tmp/ok"; then ok "clean program builds and runs"; else bad "clean program"; cat "$tmp/err"; fi

# 2. A dangling pointer fails the build, with the checker's diagnostic naming the variable.
if $nfcxx -fborrowck "$cases/dangle.cpp" -o "$tmp/dangle" 2>"$tmp/err"; then bad "dangling pointer was built"
elif grep -q 'use-after-scope: x' "$tmp/err"; then ok "dangling pointer fails the build (use-after-scope)"; else bad "dangling pointer: no diagnostic"; cat "$tmp/err"; fi

# 3. An uninitialized read fails the build.
if $nfcxx -fborrowck "$cases/uninit.cpp" -o "$tmp/uninit" 2>"$tmp/err"; then bad "uninitialized read was built"
elif grep -q 'uninitialized: x' "$tmp/err"; then ok "uninitialized read fails the build"; else bad "uninitialized read: no diagnostic"; cat "$tmp/err"; fi

# 4. Without a flag a C++ source gets a warning and builds; -fno-borrowck and NFCXX_BORROWCK=0 say nothing, nor does a C source.
if env -u NFCXX_BORROWCK $nfcxx "$cases/dangle.cpp" -o "$tmp/dangle_def" 2>"$tmp/err" && grep -q 'warning: borrow check' "$tmp/err"; then
  ok "a C++ source is checked by default, with a warning"
else bad "default build of dangle.cpp"; cat "$tmp/err"; fi
printf 'int main(void) { int *p; { int x = 1; p = &x; } return *p; }\n' >"$tmp/dangle.c"
for how in "-fno-borrowck $cases/dangle.cpp" "$tmp/dangle.c"; do
  if env -u NFCXX_BORROWCK $nfcxx $how -o "$tmp/dangle_off" 2>"$tmp/err" && ! grep -q 'borrow check' "$tmp/err"; then ok "not checked: ${how##*/}"
  else bad "checked: $how"; cat "$tmp/err"; fi
done
if NFCXX_BORROWCK=0 $nfcxx "$cases/dangle.cpp" -o "$tmp/dangle_env" 2>"$tmp/err" && ! grep -q 'borrow check' "$tmp/err"; then ok "NFCXX_BORROWCK=0 turns it off"
else bad "NFCXX_BORROWCK=0"; cat "$tmp/err"; fi
# NFCXX_BORROWCK_NOTES=1 names a checker that runs under CRuby.
if NFCXX_BORROWCK_NOTES=1 NFCXX_MRB_BACKEND=auto $nfcxx -fborrowck -c "$cases/ok.cpp" -o "$tmp/note.o" 2>"$tmp/err"; then
  if [ -n "$(NFCXX_MRB_BACKEND=auto ruby scripts/mrb.rb --which scripts/pathb-borrowck.rb)" ]; then
    grep -q 'ran under CRuby' "$tmp/err" && bad "a CRuby note with a native checker" || ok "no CRuby note with a native checker"
  else
    grep -q 'ran under CRuby' "$tmp/err" && ok "a checker under CRuby is named" || { bad "no CRuby note"; cat "$tmp/err"; }
  fi
else bad "ok.cpp"; cat "$tmp/err"; fi

# 5. The -c route checks each compile: the separate object fails, the program with no error builds.
if $nfcxx -fborrowck -c "$cases/dangle.cpp" -o "$tmp/dangle.o" 2>"$tmp/err"; then bad "-c of dangling pointer was built"
elif grep -q 'borrow check error' "$tmp/err"; then ok "-c route fails on a lifetime error"; else bad "-c route: no diagnostic"; cat "$tmp/err"; fi
if $nfcxx -fborrowck -c "$cases/ok.cpp" -o "$tmp/ok.o" 2>/dev/null && $nfcxx "$tmp/ok.o" -o "$tmp/ok2" && "$tmp/ok2"; then
  ok "-c route builds a clean object that links and runs"
else bad "-c route: clean object"; fi

# 6. A call without a contract is a note, and the rest of the function is checked; with NFCXX_BORROWCK_ASSUME=0 the function is refused.
if $nfcxx -fborrowck "$cases/refused.cpp" "$cases/callee.cpp" -o "$tmp/refused" 2>"$tmp/err" && "$tmp/refused"; then
  grep -q 'borrow check partly checked: 1 of 1 functions' "$tmp/err" && ok "a call without a contract is a note and the program builds" \
    || { bad "call without a contract: no note"; cat "$tmp/err"; }
else bad "call without a contract did not build"; cat "$tmp/err"; fi
printf 'int g(int);\nint *h(int);\nint main(int c, char **) { return *h(g(c)); }\n' >"$tmp/apart.cpp"
if ! $nfcxx -fborrowck -c "$tmp/apart.cpp" -o "$tmp/apart.o" 2>"$tmp/err"; then bad "calls that reach no local did not build"; cat "$tmp/err"
elif grep -q 'partly checked' "$tmp/err"; then bad "calls that reach no local: a note"; cat "$tmp/err"; else ok "calls that reach no local leave the function checked whole"; fi
# A checker that the kernel kills for lack of memory: a note, and the build goes on. (The checker's command names its script
# under scripts/mrb.rb and its native build when the driver starts that itself.)
mkdir -p "$tmp/shim"
printf '#!/bin/sh\ncase "$*" in *pathb-borrowck*) kill -9 $$;; esac\nexec "%s" "$@"\n' "$(command -v timeout)" >"$tmp/shim/timeout"
chmod +x "$tmp/shim/timeout"
if PATH="$tmp/shim:$PATH" $nfcxx -fborrowck -c "$cases/ok.cpp" -o "$tmp/killed.o" 2>"$tmp/err" && grep -q 'borrow check not run: the checker was killed' "$tmp/err"
then ok "a checker that is killed is a note and the program builds"; else bad "a killed checker"; cat "$tmp/err"; fi
# A front end that runs over --timeout for the check alone: a note too. (-fopenmp: the check parses by itself.)
printf '#!/bin/sh\ncase "$*" in *"--borrow --ir-loc"*) exit 124;; esac\nexec "%s" "$@"\n' "$(command -v timeout)" >"$tmp/shim/timeout"
if PATH="$tmp/shim:$PATH" $nfcxx -fborrowck -fopenmp -c "$cases/ok.cpp" -o "$tmp/slow.o" 2>"$tmp/err" && grep -q 'borrow check not run: the front end ran over' "$tmp/err"
then ok "a front end over the time limit is a note and the program builds"; else bad "a slow front end"; cat "$tmp/err"; fi
if NFCXX_BORROWCK_ASSUME=0 $nfcxx -fborrowck -c "$cases/refused.cpp" -o "$tmp/refused.o" 2>"$tmp/err" && grep -q 'borrow check not run (refused)' "$tmp/err"
then ok "refused construct is a note and the program builds"; else bad "refused construct: no note"; cat "$tmp/err"; fi
if $nfcxx -fborrowck "$cases/opaque_ok.cpp" "$cases/opaque_callee.cpp" -o "$tmp/opaque" 2>"$tmp/err" && "$tmp/opaque" && ! grep -q 'borrow check not run' "$tmp/err"
then ok "valid programs with calls that have no contract build"; else bad "opaque_ok.cpp"; cat "$tmp/err"; fi
if $nfcxx -fborrowck -c "$cases/large_local_error.cpp" -o "$tmp/large.o" 2>"$tmp/err"; then bad "a dangling pointer next to a large local was built"
elif grep -q 'borrow check error' "$tmp/err"; then ok "a function with a large local is checked"; else bad "large_local_error.cpp"; cat "$tmp/err"; fi

# A test asked twice (a call of a function that writes nothing, a read through a pointer) is one test until something is written.
if $nfcxx -fborrowck "$cases/paths_again_ok.cpp" -o "$tmp/again" 2>"$tmp/err" && "$tmp/again"; then ok "a test asked twice goes with itself"
else bad "paths_again_ok.cpp"; cat "$tmp/err"; fi
if $nfcxx -fborrowck -c "$cases/paths_again_bad.cpp" -o "$tmp/again.o" 2>"$tmp/err"; then bad "paths_again_bad.cpp was built"
else
  n=$(grep -c 'use-after-scope: k' "$tmp/err" || true)
  if [ "$n" = 11 ]; then ok "a test asked again after a write is another test (11 functions)"; else bad "paths_again_bad.cpp: $n of 11"; cat "$tmp/err"; fi
fi

# A container moved into a std::optional, or pushed into a vector of vectors, has it as the new owner of its elements.
if $nfcxx -fborrowck "$cases/moved_held_ok.cpp" -o "$tmp/opt" 2>"$tmp/err" && "$tmp/opt"; then ok "elements moved into a living owner"
else bad "moved_held_ok.cpp"; cat "$tmp/err"; fi
if $nfcxx -fborrowck -c "$cases/moved_held_bad.cpp" -o "$tmp/opt.o" 2>"$tmp/err"; then bad "moved_held_bad.cpp was built"
else
  n=$(grep -cE '^_Z[^:]*: (use-after[a-z-]*|inactive-loan):' "$tmp/err" || true)
  if [ "$n" = 6 ]; then ok "a pointer into an owner that dropped its elements (6 functions)"; else bad "moved_held_bad.cpp: $n of 6"; cat "$tmp/err"; fi
fi

# The CI gate (scripts/pathb-borrowck-gate.sh) counts what became of each function: a clean file passes, and an error fails it.
if scripts/pathb-borrowck-gate.sh -o "$tmp/gate" -f "$cases/ok.cpp" > "$tmp/err" 2>&1 && grep -q '^PASS .*checked ([1-9][0-9]* functions, 0 refused' "$tmp/err"
then ok "the CI gate passes a clean file"; else bad "the CI gate on ok.cpp"; cat "$tmp/err"; fi
if scripts/pathb-borrowck-gate.sh -o "$tmp/gate" -f "$cases/dangle.cpp" > "$tmp/err" 2>&1; then bad "the CI gate passed dangle.cpp"
elif grep -q '^FAIL .*lifetime error ([1-9]' "$tmp/err"; then ok "the CI gate fails on a lifetime error"; else bad "the CI gate on dangle.cpp"; cat "$tmp/err"; fi

# What only the driver's view finds (a function that calls something without a contract) is a warning of the gate, not a failure.
if scripts/pathb-borrowck-gate.sh -o "$tmp/gate" -f "$cases/large_local_error.cpp" > "$tmp/err" 2>&1 && grep -q '^WARN ' "$tmp/err" && grep -q 'use-after-scope: inner' "$tmp/err"
then ok "the CI gate warns of what -fborrowck finds"; else bad "the CI gate on large_local_error.cpp"; cat "$tmp/err"; fi

# 7. The compile cache keeps a checked object under its own key: one built without the flag is not taken back with it, one that was
# checked is, and a failed check stores nothing.
cached() { $nfcxx "$@" --cache="$tmp/cache" --cache-log="$tmp/cache.log" -o "$tmp/cached.o" 2>"$tmp/err"; }
for c in ok dangle; do
  : > "$tmp/cache.log"
  cached -c "$cases/$c.cpp" && cached -c "$cases/$c.cpp" || bad "cache: $c.cpp did not build without the flag"
  grep -q '^hit' "$tmp/cache.log" || bad "cache: $c.cpp was not kept without the flag"
done
: > "$tmp/cache.log"
if cached -fborrowck -c "$cases/dangle.cpp" || cached -fborrowck -c "$cases/dangle.cpp"; then bad "cache: a dangling pointer was built"
elif grep -q '^hit' "$tmp/cache.log"; then bad "cache: an unchecked object was taken back"
else ok "the compile cache gives back no unchecked object"; fi
: > "$tmp/cache.log"
if cached -fborrowck -c "$cases/ok.cpp" && ! grep -q '^hit' "$tmp/cache.log" && cached -fborrowck -c "$cases/ok.cpp" && grep -q '^hit' "$tmp/cache.log"
then ok "the compile cache gives back a checked object"
else bad "cache: a checked object was not taken back"; cat "$tmp/cache.log" "$tmp/err"; fi

# 8. [[nfcxx::unchecked]] opts a function out: its lifetime error is not reported, and it is named on standard error.
if $nfcxx -fborrowck "$cases/unchecked_attr.cpp" -o "$tmp/unchk" 2>"$tmp/err" && grep -q 'unchecked: .*not checked' "$tmp/err"; then
  ok "[[nfcxx::unchecked]] skips the function and names it"
else bad "[[nfcxx::unchecked]]: not skipped or not named"; cat "$tmp/err"; fi

# 9. A refusal in one function does not hide a lifetime error in another.
if $nfcxx -fborrowck "$cases/refusal_hides_error.cpp" -o "$tmp/hidden" 2>"$tmp/err"; then bad "a refusal hid a lifetime error"
elif grep -q 'use-after-scope: x' "$tmp/err"; then ok "a refusal does not hide a lifetime error"; else bad "refusal case: no error"; cat "$tmp/err"; fi

# 10. A direct base is a field of the derived struct: an unset base member is an uninitialized read, at the base's bytes,
#     and a program that sets it first builds and runs (be/nfcxx_ir.c ir_layout_record; docs/notes/pathb-borrowck.md).
if $nfcxx -fborrowck "$cases/layout_base.cpp" -o "$tmp/lb" 2>"$tmp/err"; then bad "unset base member was built"
elif grep -q 'uninitialized: d\[0\.\.4\]' "$tmp/err"; then ok "an unset base member is an uninitialized read"; else bad "base member: no diagnostic"; cat "$tmp/err"; fi
if $nfcxx -fborrowck "$cases/layout_base_ok.cpp" -o "$tmp/lbok" 2>"$tmp/err"; then
  "$tmp/lbok" && rc=0 || rc=$?
  if [ "$rc" = 3 ]; then ok "a set base member builds and runs"; else bad "set base member: exit $rc, expected 3"; fi
else bad "set base member did not build"; cat "$tmp/err"; fi

# 11. The gate loads the string summaries (scripts/pathb-string.effects): strlen is checked, not a refusal note.
if $nfcxx -fborrowck "$cases/string_effects.cpp" -o "$tmp/strfx" 2>"$tmp/err" && "$tmp/strfx"; then
  if grep -q 'borrow check not run\|partly checked' "$tmp/err"; then bad "strlen call: refused by the gate"; cat "$tmp/err"
  else ok "strlen is checked with the string summaries"; fi
else bad "string_effects.cpp did not build and run"; cat "$tmp/err"; fi

# 12. A temporary the lowering passes on through a pointer temporary lives to the end of its C++ full expression;
#     a reference to a temporary kept past it still dangles.
if $nfcxx -fborrowck "$cases/temp_full_expr.cpp" -o "$tmp/tfe" 2>"$tmp/err" && "$tmp/tfe"; then
  ok "a temporary passed on through a pointer temporary lives to the end of the full expression"
else bad "temp_full_expr.cpp did not build and run"; cat "$tmp/err"; fi
if $nfcxx -fborrowck "$cases/temp_dangle.cpp" -o "$tmp/tdg" 2>"$tmp/err"; then bad "a dangling reference to a temporary was built"
elif grep -q 'borrow check error' "$tmp/err"; then ok "a reference to a temporary kept past its full expression fails the build"
else bad "temp_dangle.cpp: no diagnostic"; cat "$tmp/err"; fi

# 13. std::string through the trusted contracts of its system-header functions: the program is checked in full (no
#     refusal note), and a pointer into a string's buffer that outlives the string fails the build.
if $nfcxx -fborrowck "$cases/std_string.cpp" -o "$tmp/sstr" 2>"$tmp/err" && "$tmp/sstr"; then
  if grep -q 'borrow check not run\|partly checked' "$tmp/err"; then bad "std::string program: refused by the gate"; cat "$tmp/err"
  else ok "a std::string program is checked through the string contracts"; fi
else bad "std_string.cpp did not build and run"; cat "$tmp/err"; fi
if $nfcxx -fborrowck "$cases/std_string_dangle.cpp" -o "$tmp/sdg" 2>"$tmp/err"; then bad "a dangling c_str() was built"
elif grep -q 'inactive-loan: .*c_str' "$tmp/err"; then ok "a c_str() pointer used after its string ends fails the build"
else bad "std_string_dangle.cpp: no diagnostic"; cat "$tmp/err"; fi

# 14. std::vector<int> and std::unique_ptr through the templates of scripts/pathb-containers.effects; a pointer to an
#     element used after a push_back (which may move the elements) fails the build.
if $nfcxx -fborrowck "$cases/vector_ok.cpp" -o "$tmp/vok" 2>"$tmp/err" && "$tmp/vok"; then
  if grep -q 'borrow check not run\|partly checked' "$tmp/err"; then bad "vector program: refused by the gate"; cat "$tmp/err"
  else ok "a std::vector and std::unique_ptr program is checked through the container templates"; fi
else bad "vector_ok.cpp did not build and run"; cat "$tmp/err"; fi
if $nfcxx -fborrowck "$cases/vector_invalidate.cpp" -o "$tmp/vinv" 2>"$tmp/err"; then bad "an invalidated element pointer was built"
elif grep -q 'loan-conflict: xs' "$tmp/err"; then ok "an element pointer used after push_back fails the build"
else bad "vector_invalidate.cpp: no diagnostic"; cat "$tmp/err"; fi
# 14b. The same where a function of the program does the push_back (ElementMoves; docs/notes/pathb-borrowck.md, "A callee that
#      gives a container a new array"): each caller of regrow_bad.cpp is reported, and none of regrow_ok.cpp, which runs.
if $nfcxx -fborrowck "$cases/regrow_bad.cpp" -o "$tmp/regrow" 2>"$tmp/err"; then bad "a pointer used after a callee's push_back was built"
else
  for want in '_Z6directi: loan-conflict: v ' '_Z6nestedi: loan-conflict: v ' '_Z6memberi: loan-conflict: b ' '_Z4texti: loan-conflict: s ' '_Z6secondi: loan-conflict: v '; do
    grep -q "^$want" "$tmp/err" && ok "regrow_bad.cpp: ${want%%:*}" || { bad "regrow_bad.cpp: no $want"; cat "$tmp/err"; }
  done
fi
if $nfcxx -fborrowck "$cases/regrow_ok.cpp" -o "$tmp/regrow_ok" 2>"$tmp/err" && "$tmp/regrow_ok"; then
  if grep -q 'borrow check' "$tmp/err"; then bad "regrow_ok.cpp: a note or an error"; cat "$tmp/err"; else ok "regrow_ok.cpp is checked in full and runs"; fi
else bad "regrow_ok.cpp did not build and run"; cat "$tmp/err"; fi

# 15. std::map, std::set and std::runtime_error through scripts/pathb-stdlib.effects; a pointer to a mapped value used
#     after clear() (which frees the node) fails the build.
if $nfcxx -fborrowck "$cases/map_ok.cpp" -o "$tmp/mok" 2>"$tmp/err" && "$tmp/mok"; then
  if grep -q 'borrow check not run\|partly checked' "$tmp/err"; then bad "map program: refused by the gate"; cat "$tmp/err"
  else ok "a std::map, std::set and std::runtime_error program is checked through the stdlib contracts"; fi
else bad "map_ok.cpp did not build and run"; cat "$tmp/err"; fi
if $nfcxx -fborrowck "$cases/map_invalidate.cpp" -o "$tmp/minv" 2>"$tmp/err"; then bad "a mapped-value pointer used after clear() was built"
elif grep -q 'loan-conflict: m ' "$tmp/err"; then ok "a mapped-value pointer used after clear() fails the build"
else bad "map_invalidate.cpp: no diagnostic"; cat "$tmp/err"; fi

# 16. Counted writes and stdio (scripts/pathb-string.effects, scripts/pathb-stdio.effects): memcpy initializes a local
#     buffer, snprintf and fprintf(stderr, ...) are checked, not refused; memcpy from a partly written source is an
#     uninitialized read that fails the build.
if $nfcxx -fborrowck "$cases/memcpy_ok.cpp" -o "$tmp/memok" 2>"$tmp/err" && "$tmp/memok" 2>/dev/null; then
  if grep -q 'borrow check not run\|partly checked' "$tmp/err"; then bad "memcpy/snprintf/fprintf: refused by the gate"; cat "$tmp/err"
  else ok "memcpy, snprintf and fprintf(stderr) are checked"; fi
else bad "memcpy_ok.cpp did not build and run"; cat "$tmp/err"; fi
if $nfcxx -fborrowck "$cases/memcpy_uninit.cpp" -o "$tmp/memun" 2>"$tmp/err"; then bad "memcpy of an uninitialized source was built"
elif grep -q 'uninitialized: src' "$tmp/err"; then ok "memcpy of an uninitialized source fails the build"; else bad "memcpy uninit: no diagnostic"; cat "$tmp/err"; fi

# 17. std::vector iterators through the iterator contracts of scripts/pathb-containers.effects: a range-based for and an
#     iterator loop are checked in full, and a push_back inside a range-based for over the same vector fails the build.
if $nfcxx -fborrowck "$cases/vector_range_for.cpp" -o "$tmp/vrf" 2>"$tmp/err" && "$tmp/vrf"; then
  if grep -q 'borrow check not run\|partly checked' "$tmp/err"; then bad "range-based for over a vector: refused by the gate"; cat "$tmp/err"
  else ok "a range-based for over a std::vector is checked through the iterator contracts"; fi
else bad "vector_range_for.cpp did not build and run"; cat "$tmp/err"; fi
if $nfcxx -fborrowck "$cases/vector_iter_invalidate.cpp" -o "$tmp/vii" 2>"$tmp/err"; then bad "an invalidated iterator was built"
elif grep -q 'loan-conflict: xs (&.*5beginEv' "$tmp/err"; then ok "a push_back inside a range-based for over the vector fails the build"
else bad "vector_iter_invalidate.cpp: no diagnostic"; cat "$tmp/err"; fi

# 18. Reference members and [[nfcxx::external]] fields (docs/notes/pathb-borrowck.md, "Reference members", "External
#     fields"): methods that reach what their object's reference members refer to, and a method dereferencing an external
#     field, are checked in full; a local's address stored into an external field fails the build.
if $nfcxx -fborrowck "$cases/members_ok.cpp" -o "$tmp/mem" 2>"$tmp/err" && "$tmp/mem"; then
  if grep -q 'borrow check not run\|partly checked' "$tmp/err"; then bad "reference members and external fields: refused by the gate"; cat "$tmp/err"
  else ok "reference members and an external field are checked"; fi
else bad "members_ok.cpp did not build and run"; cat "$tmp/err"; fi
if $nfcxx -fborrowck "$cases/members_external_local.cpp" -o "$tmp/mel" 2>"$tmp/err"; then bad "a local address in an external field was built"
elif grep -q 'external-field: v' "$tmp/err"; then ok "a local address stored into an external field fails the build"
else bad "members_external_local.cpp: no diagnostic"; cat "$tmp/err"; fi

# 19. Pointer members and process calls (docs/notes/pathb-borrowck.md, "Pointer members"; scripts/pathb-libc.effects):
#     constructors binding reference members and a copy constructor are inferred, and time, the dynamic loader, exit
#     and a function-local static have contracts, and temporaries of ?: and && are destroyed under tracked guard
#     flags, so the programs are checked in full.
for c in bind_ok libc_process conditional_temporaries libc_convert; do
  if $nfcxx -fborrowck "$cases/$c.cpp" -o "$tmp/$c" 2>"$tmp/err" && "$tmp/$c"; then
    if grep -q 'borrow check not run\|partly checked' "$tmp/err"; then bad "$c.cpp: refused by the gate"; cat "$tmp/err"
    else ok "$c.cpp is checked"; fi
  else bad "$c.cpp did not build and run"; cat "$tmp/err"; fi
done

# Valid C++ that was reported once (docs/notes/pathb-borrowck.md, "Valid C++"), and the wrong programs next to it.
if $nfcxx -fborrowck "$cases/valid_cxx.cpp" -o "$tmp/vcx" 2>"$tmp/err" && "$tmp/vcx"; then
  if grep -q 'borrow check not run\|partly checked' "$tmp/err"; then bad "valid_cxx.cpp: refused by the gate"; cat "$tmp/err"
  else ok "arrays set in loops, jumps into a scope, references to temporaries and thrown pointers are no errors"; fi
else bad "valid_cxx.cpp did not build and run"; cat "$tmp/err"; fi
# The front end crashes on this one, with or without the flag: gcc builds it, and a note says that it was not checked.
if $nfcxx -fborrowck "$cases/throw_braces.cpp" -o "$tmp/thb" 2>"$tmp/err" && "$tmp/thb"; then ok "a program that only gcc builds is no error"
else bad "throw_braces.cpp did not build and run"; cat "$tmp/err"; fi
if $nfcxx -fborrowck "$cases/own_new.cpp" -o "$tmp/own" 2>"$tmp/err" && "$tmp/own"; then ok "the program's own operator new and delete, and atomics with a dropped result, build"
else bad "own_new.cpp did not build and run"; cat "$tmp/err"; fi
while read -r c want; do
  if $nfcxx -fborrowck "$cases/$c.cpp" -o "$tmp/$c" 2>"$tmp/err"; then bad "$c.cpp was built"
  elif grep -q "$want" "$tmp/err"; then ok "$c.cpp fails the build ($want)"; else bad "$c.cpp: no '$want'"; cat "$tmp/err"; fi
done <<'LIST'
opaque_past use-after-scope: gone
opaque_arg use-after-scope: gone
opaque_uninit uninitialized: x
opaque_vector loan-conflict: v
opaque_guard use-after-scope: here
jump_uninit uninitialized: x
ref_temp_past use-after-scope: tmp
ref_temp_call inactive-loan: .*pass
catch_object return-local-address: exception object
throw_temp_past use-after-scope: tmp
member_temp_past use-after-scope: tmp
member_ptr_temp use-after-scope: tmp
LIST

# Heap memory after its release (--heap-use), and values that keep a dead address: each error at its place, and no other.
for c in valid_heap valid_lists valid_unwind; do
  if $nfcxx -fborrowck "$cases/$c.cpp" -o "$tmp/$c" 2>"$tmp/err" && "$tmp/$c"; then ok "$c.cpp builds and runs"
  else bad "$c.cpp did not build and run"; cat "$tmp/err"; fi
done
for c in heap_bugs dangling_values; do
  if $nfcxx -fborrowck -c "$cases/$c.cpp" -o "$tmp/$c.o" 2>"$tmp/err"; then bad "$c.cpp was built"; fi
  grep -oE '_Z[0-9]+[a-z_]+[^ ]*: [a-z-]+: .* at .*:[0-9]+$' "$tmp/err" | sed -E 's/^_Z[0-9]+([a-z_]+)i: ([a-z-]+): ([^ ]*).*:([0-9]+)$/\1 \2 \3 \4/' | sort >"$tmp/$c.got"
done
sort >"$tmp/heap_bugs.want" <<'LIST'
use use-after-free p 9
twice double-free p 10
member use-after-free h 11
walk use-after-free p 15
callee use-after-free p 19
mallocd use-after-free p 20
moved use-after-move a 21
unique_scope use-after-free a 22
unique_reset use-after-free a 23
shared_temp use-after-free tmp 24
second_round use-after-free p 25
known_test use-after-free p 26
LIST
sort >"$tmp/dangling_values.want" <<'LIST'
list_assigned inactive-loan &_ZNSt16initializer_listIiEC1EPKim#1 9
partly_constant use-after-scope tmp 10
in_struct return-local-address k 11
list_returned return-local-address tmp 12
by_reference return-local-address k 13
beside_volatile use-after-scope k 14
through_call inactive-loan &_ZNSt16initializer_listIiEC1EPKim#1 16
passed_late inactive-loan &_ZNSt16initializer_listIiEC1EPKim#1 18
temp_string loan-conflict tmp.1 19
temp_in_arm loan-conflict tmp.3 20
temp_of_max use-after-scope tmp 21
temp_of_max use-after-scope tmp.2 21
one_reserve loan-conflict s 22
LIST
for c in heap_bugs dangling_values; do
  if diff "$tmp/$c.want" "$tmp/$c.got"; then ok "$c.cpp: each error is reported at its place"; else bad "$c.cpp: other errors than the listed"; fi
done

# A local that only some path to its read sets: an error with -fborrowck-init, not with -fborrowck.
if $nfcxx -fborrowck "$cases/maybe_uninit.cpp" -o "$tmp/mu" 2>"$tmp/err" && "$tmp/mu"; then ok "a local that may be set builds with -fborrowck"
else bad "maybe_uninit.cpp did not build and run"; cat "$tmp/err"; fi
if $nfcxx -fborrowck-init "$cases/maybe_uninit.cpp" -o "$tmp/mui" 2>"$tmp/err"; then bad "maybe_uninit.cpp was built with -fborrowck-init"
elif grep -q 'uninitialized: x' "$tmp/err"; then ok "a local that may not be set fails the build with -fborrowck-init"; else bad "maybe_uninit.cpp: no diagnostic"; cat "$tmp/err"; fi

# -fborrowck=warn: the error is printed and the program is built; a refused construct says nothing.
if $nfcxx -fborrowck=warn "$cases/dangle.cpp" -o "$tmp/w1" 2>"$tmp/err" && [ -x "$tmp/w1" ] && grep -q 'warning: borrow check' "$tmp/err" && grep -q 'use-after-scope: x' "$tmp/err"
then ok "-fborrowck=warn warns and builds"; else bad "-fborrowck=warn on dangle.cpp"; cat "$tmp/err"; fi
if $nfcxx -fborrowck=warn -c "$cases/refused.cpp" -o "$tmp/w2.o" 2>"$tmp/err" && [ -s "$tmp/w2.o" ] && [ ! -s "$tmp/err" ]
then ok "-fborrowck=warn says nothing of a refused construct"; else bad "-fborrowck=warn on refused.cpp"; cat "$tmp/err"; fi

# One parse prints both IRs (pathb-dump.rb --borrow-out): each is what a run of its own prints.
dump() { scripts/pathb-dump.rb --ir "$@" "$cases/valid_cxx.cpp" 2>/dev/null; }
dump --ir-fresh --ir-noinline >"$tmp/ir1"; dump --borrow --ir-loc >"$tmp/ir2"; dump --ir-fresh --ir-noinline --borrow-out="$tmp/ir4" >"$tmp/ir3"
for _ in $(seq 200); do [ -e "$tmp/ir4" ] && break; sleep 0.05; done   # (written beside the compile, which does not wait for it)
if [ -s "$tmp/ir1" ] && [ -s "$tmp/ir2" ] && cmp -s "$tmp/ir1" "$tmp/ir3" && cmp -s "$tmp/ir2" "$tmp/ir4"
then ok "one parse prints the compile's IR and the checker's"; else bad "--borrow-out differs from two runs"; fi
# With -fopenmp the check has a parse of its own.
if $nfcxx -fborrowck -fopenmp "$cases/valid_cxx.cpp" -o "$tmp/omp" 2>"$tmp/err" && "$tmp/omp"; then ok "-fopenmp"; else bad "-fopenmp on valid_cxx.cpp"; cat "$tmp/err"; fi
if $nfcxx -fborrowck -fopenmp -c "$cases/dangle.cpp" -o "$tmp/omp.o" 2>/dev/null; then bad "-fopenmp: dangle.cpp was built"; else ok "-fopenmp: a lifetime error"; fi

# A failed check leaves the object that was there, and no other file.
mkdir "$tmp/keep"; echo old > "$tmp/keep/x.o"
$nfcxx -fborrowck -c "$cases/dangle.cpp" -o "$tmp/keep/x.o" 2>/dev/null && bad "dangle.cpp was built"
if [ "$(cat "$tmp/keep/x.o")" = old ] && [ "$(ls "$tmp/keep")" = x.o ]; then ok "a failed check leaves the output as it was"
else bad "a failed check changed the output"; ls -l "$tmp/keep"; fi

# Where they are kept when no directory is named: the user's cache directory, from which old versions of the checker go.
printf 'int global;\nint *pick(int *p) { return *p ? &global : nullptr; }\n' > "$tmp/own.cpp"
own="$tmp/own-cache/nfcxx/borrowck"
mkdir -p "$own/0123456789abcdef" "$own/fedcba9876543210" "$own/not-a-version"
touch -d '30 days ago' "$own/0123456789abcdef" "$own/not-a-version"
XDG_CACHE_HOME="$tmp/own-cache" NFCXX_BORROWCK_CACHE= NFCXX_CACHE= $nfcxx -fborrowck -c "$tmp/own.cpp" -o "$tmp/own.o" 2>"$tmp/err" || { bad "cache: default directory"; cat "$tmp/err"; }
if [ "$(find "$own" -type f | wc -l)" -gt 0 ]; then ok "cache: kept in the user's cache directory by default"; else bad "cache: nothing kept by default"; fi
if [ ! -e "$own/0123456789abcdef" ] && [ -d "$own/fedcba9876543210" ] && [ -d "$own/not-a-version" ]; then ok "cache: only old versions are removed"
else bad "cache: the wrong directories were removed"; ls "$own"; fi
XDG_CACHE_HOME="$tmp/no-cache" NFCXX_BORROWCK_CACHE=0 $nfcxx -fborrowck -c "$tmp/own.cpp" -o "$tmp/own.o" 2>"$tmp/err"
[ ! -e "$tmp/no-cache" ] && ok "cache: NFCXX_BORROWCK_CACHE=0 keeps nothing" || bad "cache: NFCXX_BORROWCK_CACHE=0 wrote results"

# Kept results (--cache=DIR, NFCXX_BORROWCK_CACHE): the caller's text is the same in both programs, what its callee returns is not, so
# neither may be judged by what was kept of the other. Lines before a function change nothing.
kept="$tmp/kept"
caller='int *caller() { int local = 1; return pick(&local); }'
printf 'int global;\nint *pick(int *p) { return *p ? &global : nullptr; }\n%s\n' "$caller" > "$tmp/keep_ok.cpp"
printf 'int global;\nint *pick(int *p) { return *p ? p : nullptr; }\n%s\n' "$caller" > "$tmp/keep_bad.cpp"
for round in cold kept; do
  if NFCXX_BORROWCK_CACHE=$kept $nfcxx -fborrowck -c "$tmp/keep_ok.cpp" -o "$tmp/keep.o" 2>"$tmp/err"; then ok "cache ($round): a valid program"
  else bad "cache ($round): a valid program"; cat "$tmp/err"; fi
  if NFCXX_BORROWCK_CACHE=$kept $nfcxx -fborrowck -c "$tmp/keep_bad.cpp" -o "$tmp/keep.o" 2>"$tmp/err"; then bad "cache ($round): a dangling pointer was built"
  elif grep -q '_Z6callerv: inactive-loan' "$tmp/err"; then ok "cache ($round): the callee's change is seen"; else bad "cache ($round): no diagnostic"; cat "$tmp/err"; fi
done
entries=$(find "$kept" -type f | wc -l)
[ "$entries" -gt 0 ] && ok "cache: results are kept" || bad "cache: nothing was kept"
sed -i '1i // a line\n// and another' "$tmp/keep_ok.cpp"
NFCXX_BORROWCK_CACHE=$kept $nfcxx -fborrowck -c "$tmp/keep_ok.cpp" -o "$tmp/keep.o" 2>"$tmp/err" || bad "cache: moved lines"
[ "$(find "$kept" -type f | wc -l)" = "$entries" ] && ok "cache: moved lines keep the results" || bad "cache: moved lines made new entries"
# (a damaged entry is not used)
find "$kept" -type f -exec sh -c 'for f; do tail -c +2 "$f" > "$f.x"; mv "$f.x" "$f"; done' sh {} +
NFCXX_BORROWCK_CACHE=$kept $nfcxx -fborrowck -c "$tmp/keep_bad.cpp" -o "$tmp/keep.o" 2>"$tmp/err" && bad "cache: damaged entries hide an error" || ok "cache: damaged entries are not used"

# What a callee does with the elements of a container is no part of its summary (TakesBuffer finds it in the bodies): the caller's text
# and the summary of hand are the same in both programs, so the key of the caller has that fact too. Each program gets the answer it
# gets with nothing kept, whichever of them filled the directory.
takes="$tmp/takes"
hand='#include <vector>\n__attribute__((noinline)) void hand(std::vector<int> &to, std::vector<int> &from, int n) { if (n > 100) throw 1; %s }\nint caller(int n) { std::vector<int> v(3, n); std::vector<int> k; int *q = v.data(); hand(k, v, n); return *q; }\n'
printf "$hand" 'to = std::move(from);' > "$tmp/take_mv.cpp"
printf "$hand" 'to = from; from.clear(); from.shrink_to_fit();' > "$tmp/take_cp.cpp"
for name in take_mv take_cp; do NFCXX_BORROWCK_CACHE=0 $nfcxx -fborrowck -c "$tmp/$name.cpp" -o "$tmp/take.o" 2>"$tmp/$name.plain" || true; done
for round in cold kept; do
  for name in take_mv take_cp; do
    NFCXX_BORROWCK_CACHE=$takes $nfcxx -fborrowck -c "$tmp/$name.cpp" -o "$tmp/take.o" 2>"$tmp/err" || true
    if cmp -s "$tmp/$name.plain" "$tmp/err"; then ok "cache ($round): $name is judged by what its own callee moves"
    else bad "cache ($round): $name got another program's answer"; diff "$tmp/$name.plain" "$tmp/err"; fi
  done
done

# And whether a callee gives a container a new array (ElementMoves) is no part of its summary either.
regrows="$tmp/regrows"
fill='#include <vector>\n__attribute__((noinline)) void fill(std::vector<int> &v, int n) { if (n > 100) throw 1; %s }\nint caller(int n) { std::vector<int> v(3, n); int *q = v.data(); fill(v, n); return *q; }\n'
printf "$fill" 'v.push_back(n);' > "$tmp/fill_push.cpp"
printf "$fill" 'v.back() = n;' > "$tmp/fill_set.cpp"
for name in fill_push fill_set; do NFCXX_BORROWCK_CACHE=0 $nfcxx -fborrowck -c "$tmp/$name.cpp" -o "$tmp/fill.o" 2>"$tmp/$name.plain" || true; done
grep -q 'loan-conflict: v' "$tmp/fill_push.plain" && ! grep -q 'borrow check' "$tmp/fill_set.plain" && ok "cache: the two callees differ with nothing kept" \
  || { bad "cache: fill_push and fill_set"; cat "$tmp/fill_push.plain" "$tmp/fill_set.plain"; }
for order in "fill_set fill_push" "fill_push fill_set"; do
  rm -rf "$regrows"
  for round in cold kept; do
    for name in $order; do
      NFCXX_BORROWCK_CACHE=$regrows $nfcxx -fborrowck -c "$tmp/$name.cpp" -o "$tmp/fill.o" 2>"$tmp/err" || true
      if cmp -s "$tmp/$name.plain" "$tmp/err"; then ok "cache ($round, $order): $name is judged by what its own callee does to the vector"
      else bad "cache ($round, $order): $name got another program's answer"; diff "$tmp/$name.plain" "$tmp/err"; fi
    done
  done
done

# The same for the walk that looks for released memory (HeapUse): the caller's text does not change, what its callee releases does.
heapcache="$tmp/heapkept"
# (only the walk of a large function is kept: HeapUse::KEPT_FORMS)
pad=$(for i in $(seq 60); do printf 'sink += %s; ' "$i"; done)
heap_caller="int main() { $pad int *p = new int(1); drop(p); return *p; }"
printf 'int sink;\nvoid drop(int *p) { %s sink += *p; }\n%s\n' "$pad" "$heap_caller" > "$tmp/heap_ok.cpp"
printf 'int sink;\nvoid drop(int *p) { delete p; }\n%s\n' "$heap_caller" > "$tmp/heap_bad.cpp"
member_caller="int main() { $pad Box b{new int(1)}; int *p = b.p; drop(&b); return *p; }"
printf 'struct Box { int *p; };\nint sink;\nvoid drop(Box *b) { %s sink += *b->p; }\n%s\n' "$pad" "$member_caller" > "$tmp/member_ok.cpp"
printf 'struct Box { int *p; };\nint sink;\nvoid drop(Box *b) { delete b->p; }\n%s\n' "$member_caller" > "$tmp/member_bad.cpp"
# (and only where it is asked for: the same compile keeps more with it than without)
for heap in 0 1; do
  NFCXX_BORROWCK_HEAP_CACHE=$heap NFCXX_BORROWCK_CACHE="$tmp/heap$heap" $nfcxx -fborrowck -c "$tmp/heap_ok.cpp" -o "$tmp/heap.o" 2>"$tmp/err" || { bad "heap cache: a valid program"; cat "$tmp/err"; }
done
if [ "$(find "$tmp/heap1" -type f | wc -l)" -gt "$(find "$tmp/heap0" -type f | wc -l)" ]; then ok "heap cache: walks are kept only when asked for"
else bad "heap cache: NFCXX_BORROWCK_HEAP_CACHE changed nothing"; fi
for name in heap member; do
  for round in cold kept; do
    NFCXX_BORROWCK_HEAP_CACHE=1 NFCXX_BORROWCK_CACHE=$heapcache $nfcxx -fborrowck -c "$tmp/${name}_ok.cpp" -o "$tmp/heap.o" 2>"$tmp/err" || { bad "$name cache ($round): a valid program"; cat "$tmp/err"; }
    if NFCXX_BORROWCK_HEAP_CACHE=1 NFCXX_BORROWCK_CACHE=$heapcache $nfcxx -fborrowck -c "$tmp/${name}_bad.cpp" -o "$tmp/heap.o" 2>"$tmp/err"; then bad "$name cache ($round): a released pointer was used"
    elif grep -q 'use-after-free' "$tmp/err"; then ok "$name cache ($round): the callee's release is seen"; else bad "$name cache ($round): no diagnostic"; cat "$tmp/err"; fi
  done
done

# The checker gives the same answer with a cache that other programs filled (their functions have the same names) and with several
# processes (--jobs): a program large enough for them, with one error in it.
ruby -e 'puts "int sink;"
500.times { |i| puts "static int *step#{i}(int *p, int n) { int a = n, b = 2; for (int k = 0; k < n; k++) { a += b * k; if (a > *p) b = a - *p; else *p += b; } sink = a; return #{i == 0 ? "p" : "step#{i - 1}(p, a)"}; }" }
puts "int *last() { int local = 1; return step499(&local, 2); }"' > "$tmp/many.cpp"
scripts/pathb-dump.rb --ir --borrow -std=c++20 "$tmp/many.cpp" > "$tmp/many.ir" 2> "$tmp/err" || bad "jobs: the front end failed"
check() { local out=$1 ir=$2 rc=0; shift 2; scripts/mrb.rb scripts/pathb-borrowck.rb --infer-loan-ends --infer-summaries --assume-calls "$@" "$ir" > "$out" 2> "$out.err" || rc=$?; echo "rc $rc" >> "$out"; }
mkdir -p "$tmp/shared"
check "$tmp/one" "$tmp/many.ir"
check "$tmp/three" "$tmp/many.ir" --jobs 3
check "$tmp/both" "$tmp/many.ir" --jobs 3 --cache "$tmp/shared"
check "$tmp/again" "$tmp/many.ir" --jobs 3 --cache "$tmp/shared"
TMPDIR=/nonexistent check "$tmp/nodir" "$tmp/many.ir" --jobs 3
grep -q 'rc 1' "$tmp/one" && grep -q '^_Z4lastv: inactive-loan' "$tmp/one" && ok "jobs: the error is found" || { bad "jobs: no error"; tail -3 "$tmp/one"; }
for how in three both again nodir; do
  cmp -s "$tmp/one" "$tmp/$how" && cmp -s "$tmp/one.err" "$tmp/$how.err" && ok "jobs: the same answer ($how)" || bad "jobs: another answer ($how)"
done
same=0
for ir in tests/pathb-borrow/summaries/*.ir tests/pathb-borrow/inferred/*.ir; do
  check "$tmp/plain" "$ir"; check "$tmp/first" "$ir" --cache "$tmp/shared"; check "$tmp/second" "$ir" --cache "$tmp/shared"
  if cmp -s "$tmp/plain" "$tmp/first" && cmp -s "$tmp/plain" "$tmp/second"; then same=$((same + 1)); else bad "shared cache: $ir"; fi
done
[ "$same" -gt 0 ] && ok "shared cache: $same programs have the same answers"

# Objects that keep pointers (constructors that take a view by value, spans, optionals), and iterators around erase(it): the valid
# programs build and run with no error, and each `// ERROR:` line of the others is reported.
for src in kept erase element element_target optional released outlived moved; do
  if $nfcxx -std=c++20 -fborrowck "$cases/${src}_ok.cpp" -o "$tmp/${src}_ok" 2>"$tmp/err" && "$tmp/${src}_ok"; then ok "${src}_ok.cpp: nothing reported"
  else bad "${src}_ok.cpp"; cat "$tmp/err"; fi
  if $nfcxx -std=c++20 -fborrowck -c "$cases/${src}_bad.cpp" -o "$tmp/$src.o" 2>"$tmp/err"; then bad "${src}_bad.cpp was built"; fi
  while IFS= read -r want; do
    if grep -Fq -- "$want" "$tmp/err"; then ok "${src}_bad.cpp: $want"; else bad "${src}_bad.cpp: no $want"; fi
  done < <(sed -n 's,^// ERROR: ,,p' "$cases/${src}_bad.cpp")
done

# Helpers with inferred summaries (helpers.h): the valid callers are checked whole and run, each bug is reported at its line, and a
# summary that cannot say what a helper needs leaves its callers partly checked.
if $nfcxx -std=c++20 -fborrowck -c "$cases/helpers_ok.cpp" -o "$tmp/helpers.o" 2>"$tmp/err" && ! [ -s "$tmp/err" ] &&
  $nfcxx "$tmp/helpers.o" "$cases/helpers_callee.cpp" -o "$tmp/helpers" && "$tmp/helpers"
then ok "helpers_ok.cpp: checked whole, nothing reported"; else bad "helpers_ok.cpp"; cat "$tmp/err"; fi
if $nfcxx -std=c++20 -fborrowck -c "$cases/helpers_bad.cpp" -o "$tmp/helpers.o" 2>"$tmp/err"; then bad "helpers_bad.cpp was built"; fi
grep -E '^_Z[^ ]*: [a-z-]+: ' "$tmp/err" | sed -E 's/^(_Z[^:]*): ([a-z-]+): .*:([0-9]+)$/\1 \2 \3/' | sort >"$tmp/helpers.got"
sed -n 's,^// ERROR: ,,p' "$cases/helpers_bad.cpp" | sort >"$tmp/helpers.want"
if diff "$tmp/helpers.want" "$tmp/helpers.got"; then ok "helpers_bad.cpp: each error is reported at its place"; else bad "helpers_bad.cpp: other errors than the listed"; fi
if $nfcxx -std=c++20 -fborrowck -c "$cases/helpers_partly.cpp" -o "$tmp/helpers.o" 2>"$tmp/err" && grep -q 'partly checked: 2 of ' "$tmp/err"
then ok "helpers_partly.cpp: the callers stay partly checked"; else bad "helpers_partly.cpp"; cat "$tmp/err"; fi

# The passes over a function (without loops, with nested ones, with a handler in one): each error at its line, in the order of the function.
if $nfcxx -std=c++20 -fborrowck "$cases/passes_ok.cpp" -o "$tmp/passes" 2>"$tmp/err" && ! [ -s "$tmp/err" ] && "$tmp/passes"
then ok "passes_ok.cpp: checked whole, nothing reported"; else bad "passes_ok.cpp"; cat "$tmp/err"; fi
if $nfcxx -std=c++20 -fborrowck -c "$cases/passes_bad.cpp" -o "$tmp/passes.o" 2>"$tmp/err"; then bad "passes_bad.cpp was built"; fi
grep -E '^_Z[^ ]*: [a-z-]+: ' "$tmp/err" | sed -E 's/^(_Z[^:]*): ([a-z-]+): .*:([0-9]+)$/\1 \2 \3/' >"$tmp/passes.got"
sed -n 's,^// ERROR: ,,p' "$cases/passes_bad.cpp" >"$tmp/passes.want"
if diff "$tmp/passes.want" "$tmp/passes.got"; then ok "passes_bad.cpp: each error is reported at its place"; else bad "passes_bad.cpp: other errors than the listed"; fi

if $nfcxx -std=c++20 -fborrowck -c "$cases/own_library_functions.cpp" -o "$tmp/own.o" 2>"$tmp/err"
then ok "own_library_functions.cpp: no error against a contract of the library"; else bad "own_library_functions.cpp"; cat "$tmp/err"; fi

# Every route of the driver checks: its plan, the general route (which another NFCXX_ variable selects), several sources, an
# explicit --backend=pathb and --freestanding.
echo 'int g() { return 0; }' > "$tmp/g.cpp"
route() {
  local what=$1; shift
  if "$@" -fborrowck "$cases/dangle.cpp" -o "$tmp/route" 2>"$tmp/err"; then bad "$what: a dangling pointer was built"
  elif grep -q 'use-after-scope: x' "$tmp/err" && ! grep -q 'did not build' "$tmp/err"; then ok "$what: checked"
  else bad "$what: no diagnostic, or gcc was tried"; cat "$tmp/err"; fi
}
route "general route" env NFCXX_TEST_UNKNOWN=1 $nfcxx
route "two sources" $nfcxx "$tmp/g.cpp"
route "two sources, general route" env NFCXX_TEST_UNKNOWN=1 $nfcxx "$tmp/g.cpp"
route "--backend=pathb" $nfcxx --backend=pathb
route "--freestanding" $nfcxx --backend=pathb --freestanding

# The reader's memory under plain ruby, which is what runs the checker where the driver has no compiled helpers: a list taken off the end
# of the open items must not share their buffer (it took over 6 GB for a module of 25 MB).
{ echo '(ir-module "many" (layout (short 2) (int 4) (long 8) (long_long 8) (pointer 8) (float 4) (double 8) (long_double 16)))'
  seq 1 30000 | sed 's/.*/(data "d&" (const) (align 4) (bytes 1 2 3 4 5 6 7 8))/'; } >"$tmp/many.ir"
(ulimit -v 1500000; ruby scripts/pathb-borrowck.rb "$tmp/many.ir") >"$tmp/many.out" 2>&1 || true   # (it has no function: refused)
if grep -q '^refused: no functions to analyze' "$tmp/many.out"
then ok "a module of many forms is read in little memory by ruby"; else bad "the reader's memory"; tail -2 "$tmp/many.out" | cut -c1-200; fi

# The search for a summary does not try every byte of a large object as what a result points to, once a run says that it is none of them
# (tools/pathb-jit/jit.cpp took 50 s; this one runs into the limit, and is done in about a second).
NFCXX_PATHB_BORROW=1 ruby scripts/pathb-dump.rb --ir "$cases/helpers_name_in_large_object.cpp" >"$tmp/large.ir" 2>"$tmp/err"
if timeout 60 ruby scripts/pathb-borrowck.rb --assume-calls --lenient-init --heap-use --emitted-only --infer-loan-ends --infer-summaries \
     $(printf -- "--effects %s " scripts/pathb-*.effects) "$tmp/large.ir" >"$tmp/large.out" 2>&1 &&
   grep -q '^inferred: (call-effects "_Z7name_ofP5TablePv" (returns (ptr (const char)) (external))' "$tmp/large.out"
then ok "helpers_name_in_large_object.cpp: the summary is found in time"; else bad "helpers_name_in_large_object.cpp"; tail -3 "$tmp/err" "$tmp/large.out" | cut -c1-200; fi

# What one run of a function shows for every candidate is not tried again: an argument passed on where external memory is needed, a place
# where no pointer is stored, a call that no result or stored pointer explains. The summaries are those of the whole search, and
# copy_part, where the pointer is stored, keeps its source. The most runs each may take: they took 24, 27 and 3.
NFCXX_PATHB_BORROW=1 ruby scripts/pathb-dump.rb --ir "$cases/helpers_passed_on.cpp" >"$tmp/passed.ir" 2>"$tmp/err"
ruby tests/borrowck/search_runs.rb "$tmp/passed.ir" scripts/pathb-*.effects 2>"$tmp/passed.out" >/dev/null || true
searched() { # NAME MOST SUMMARY-PART...
  local name=$1 most=$2 line n; shift 2
  line=$(grep "^$name " "$tmp/passed.out") || { bad "search of $name: no line"; tail -3 "$tmp/err" "$tmp/passed.out" | cut -c1-200; return; }
  n=$(echo "$line" | cut -d' ' -f2)
  for part in "$@"; do
    case $line in *"$part"*) ;; *) bad "search of $name: no $part"; echo "$line" | cut -c1-400; return;; esac
  done
  if [ "$n" -le "$most" ]; then ok "search of $name: $n runs"; else bad "search of $name: $n runs, at most $most expected"; fi
}
searched _Z4takeB5cxx11P6HolderRK5NamedS3_ 17 '(returns void)' '(external (struct "Holder")) (read (struct "Named")) (read (struct "Named"))'
searched _Z7replaceP5WholePKS_ 9 '(loaded 1 32 exact)' '(args (external (struct "Whole")) (read (struct "Whole")))'
searched _Z9copy_partR4PartRKS_ 3 '(into 0 0 (loaded 1 0 exact))'

if [ "$fail" = 0 ]; then echo "borrowck: all checks passed"; else echo "borrowck: FAILED"; exit 1; fi
