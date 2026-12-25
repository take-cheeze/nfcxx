#!/usr/bin/env bash
# qbemir's profile-guided tier-up (docs/notes/qbe-mir.md, "Tiering", "Profile-guided tier-up"; tools/qbe-mir/qbeprof.c):
# what the sljit tier's profile gives MIR when a hot function is compiled again.
#   - inlining (QBEMIR_TIERINLINE): QBE's tests with --sljit at QBEMIR_TIERUP=1, with the default size and with a
#     size that takes every callee the rules allow (the output as expected, and calls were inlined);
#     il/prof_inline.ssa (calls a tier-up may inline and calls it must leave alone) against MIR alone, at several
#     counts, in the background, and with inlining off (nothing inlined then);
#     the kernels of sljit/prof-kernels.ssa against -O2's results;
#     exceptions through inlined frames (sljit/eh-host.cpp, sljit/tier-host.cpp) with every callee inlined.
#   - guarded devirtualization (QBEMIR_TIERDEVIRT): il/prof_devirt.ssa (indirect calls of one target, of several, of
#     a target that changes after the tier-up, of targets that cannot be inlined) against MIR alone: sites are split
#     at counts that let the sljit code run first, none with QBEMIR_TIERDEVIRT=0; the kernels with indirect calls;
#     sljit/prof-host.c: the kernels in four threads at once (targets recorded and tier-ups made under races).
#   - value versions (QBEMIR_TIERVALUES=1; off by default): il/prof_values.ssa (an argument with one value, one that
#     changes after the tier-up, a w, two at once, a recursive function, ones that vary or fold nothing) against MIR
#     alone: versions are made at counts of 16 and more, none without the switch; the kernel with a constant argument;
#     QBE's tests and the threads with the switch on.
#   tests/qbe-mir/tierprof.sh [--bench]     build first: scripts/setup-qbe-mir.sh
# --bench also prints the measurements of the note: each kernel with sljit alone, tiered without the profile
# (QBEMIR_TIERINLINE=0), tiered with it, and MIR -O2 alone; and, where valgrind is installed, the instructions the
# calls after the first execute (callgrind: wall time on a shared machine is noisy).
set -uo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
. "$root/tests/qbe-mir/arch.sh"
lib=$qmdir/libqbemir.a
run=$qmdir/qbemir-run
[ -f "$lib" ] || { echo "qbe-mir tierprof: ${lib#$root/} is not built (scripts/setup-qbe-mir.sh)" >&2; exit 2; }
x=("${qmexec[@]}")
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
d=$root/tests/qbe-mir/sljit
fail=0
PROFOFF="QBEMIR_TIERINLINE=0 QBEMIR_TIERDEVIRT=0 QBEMIR_TIERVALUES=0"   # tiering as it was without the profile

extract() {
  awk "/^# >>> $1/ { p = 1; next } /^# <<</ { p = 0 } p" "$2" | sed -e 's/# //' -e 's/#$//'
}

# QBE's tests through qbemir-run (those with a gcc-built host and the refused ones are run.sh's; dark.ssa compares the
# return addresses of its own recursive calls, which a tier-up in mid-recursion changes: see tierup.sh)
skip=$(awk '!/^#/ {print $1}' "$qmexp")
bench=${1:-}
for c in "1  " "1 1000 " "3  " "20  1" "100 1000 1"; do
  # shellcheck disable=SC2086
  set -- $c; tu=$1 inl=${2:-} val=${3:-}
  case $c in *"  "*) inl= val=${2:-} ;; esac
  pass=0 bad=0 calls=0 fns=0 dev=0 ver=0
  for t in "$root"/3rd/qbe/test/[!_]*.ssa "$root"/tests/qbe-mir/il/*.ssa; do
    n=$(basename "$t")
    if qmskip "$t" || grep -qx "$n" <<<"$skip" || [ "$n" = dark.ssa ]; then continue; fi
    extract driver "$t" > "$tmp/drv.c"
    extract output "$t" > "$tmp/out"
    args=()
    [ -s "$tmp/drv.c" ] && args=(--driver "$tmp/drv.c")
    QBEMIR_TIERUP=$tu QBEMIR_TIERINLINE=$inl QBEMIR_TIERVALUES=$val timeout 60 "${x[@]}" "$run" --sljit --time "${args[@]}" "$t" -- a b c > "$tmp/got" 2> "$tmp/err"
    rc=$?
    if [ -s "$tmp/out" ]; then tr -d '\r' < "$tmp/got" | diff -u - "$tmp/out" > "$tmp/diff"; ok=$?; else ok=$rc; fi
    if [ $ok -eq 0 ]; then pass=$((pass+1)); else bad=$((bad+1)); fail=1; echo "FAIL $n (status $rc, QBEMIR_TIERUP=$tu QBEMIR_TIERINLINE=$inl QBEMIR_TIERVALUES=$val)"; fi
    p=$(sed -n 's/.*profile: \([0-9]*\) calls inlined in \([0-9]*\) [a-z ]*, \([0-9]*\) indirect[a-z ]*, \([0-9]*\) versions.*/\1 \2 \3 \4/p' "$tmp/err")
    # shellcheck disable=SC2086
    [ -n "$p" ] && { set -- $p; calls=$((calls + $1)); fns=$((fns + $2)); dev=$((dev + $3)); ver=$((ver + $4)); }
  done
  echo "QBE's tests at QBEMIR_TIERUP=$tu QBEMIR_TIERINLINE=${inl:-(default)} QBEMIR_TIERVALUES=${val:-(default)}: $pass passed, $bad failed; $calls calls inlined in $fns functions, $dev indirect calls test for their target, $ver versions"
  [ $calls -gt 0 ] || { echo "FAIL: nothing was inlined"; fail=1; }
done

# calls a tier-up may inline, and calls it must leave alone
"${x[@]}" "$run" "$root/tests/qbe-mir/il/prof_inline.ssa" > "$tmp/want" || { echo "il/prof_inline.ssa: FAIL with MIR alone"; fail=1; }
for e in "QBEMIR_TIERUP=0" "QBEMIR_TIERUP=1" "QBEMIR_TIERUP=2" "QBEMIR_TIERUP=7" "QBEMIR_TIERUP=1000" \
         "QBEMIR_TIERUP=1 QBEMIR_TIERINLINE=1000" "QBEMIR_TIERUP=1 QBEMIR_TIERINLINE=4" "QBEMIR_TIERUP=1 QBEMIR_TIERINLINE=0" \
         "QBEMIR_TIERBG=1 QBEMIR_TIERUP=50"; do
  # shellcheck disable=SC2086
  env $e "${x[@]}" "$run" --sljit --time "$root/tests/qbe-mir/il/prof_inline.ssa" > "$tmp/got" 2> "$tmp/err"
  n=$(sed -n 's/.*profile: \([0-9]*\) calls inlined.*/\1/p' "$tmp/err")
  want=some
  case $e in *TIERUP=0*|*TIERINLINE=0*) want=none ;; esac
  if { if [ $want = some ]; then [ "${n:-0}" -gt 0 ]; else [ -z "$n" ]; fi; } && cmp -s "$tmp/got" "$tmp/want"; then
    echo "il/prof_inline.ssa with $e: as MIR's (${n:-0} calls inlined)"
  else echo "il/prof_inline.ssa with $e: FAIL (${n:-0} calls inlined, $want expected)"; diff "$tmp/got" "$tmp/want" | head -5; fail=1; fi
done

# indirect calls: split where the sljit code ran first (the counts above 2), and never with QBEMIR_TIERDEVIRT=0
"${x[@]}" "$run" "$root/tests/qbe-mir/il/prof_devirt.ssa" > "$tmp/want" || { echo "il/prof_devirt.ssa: FAIL with MIR alone"; fail=1; }
for e in "QBEMIR_TIERUP=0" "QBEMIR_TIERUP=1" "QBEMIR_TIERUP=20" "QBEMIR_TIERUP=1000" "QBEMIR_TIERUP=20000" \
         "QBEMIR_TIERUP=100 QBEMIR_TIERINLINE=1000" "QBEMIR_TIERUP=100 QBEMIR_TIERINLINE=0" "QBEMIR_TIERUP=100 QBEMIR_TIERDEVIRT=0" \
         "QBEMIR_TIERBG=1 QBEMIR_TIERUP=100"; do
  # shellcheck disable=SC2086
  env $e "${x[@]}" "$run" --sljit --time "$root/tests/qbe-mir/il/prof_devirt.ssa" > "$tmp/got" 2> "$tmp/err"
  n=$(sed -n 's/.*profile: .* \([0-9]*\) indirect calls test.*/\1/p' "$tmp/err")
  want=any
  case $e in *TIERUP=0*|*TIERUP=1|*TIERINLINE=0*|*TIERDEVIRT=0*) want=none ;; *TIERBG*) ;; *) want=some ;; esac
  if { case $want in some) [ "${n:-0}" -gt 0 ] ;; none) [ "${n:-0}" -eq 0 ] ;; esac; } && cmp -s "$tmp/got" "$tmp/want"; then
    echo "il/prof_devirt.ssa with $e: as MIR's (${n:-0} indirect calls test for their target)"
  else echo "il/prof_devirt.ssa with $e: FAIL (${n:-0} indirect calls split, $want expected)"; diff "$tmp/got" "$tmp/want" | head -5; fail=1; fi
done

# arguments with one value (QBEMIR_TIERVALUES=1): a version where the sljit code could sample (a count of 16 or
# more), never without the switch
"${x[@]}" "$run" "$root/tests/qbe-mir/il/prof_values.ssa" > "$tmp/want" || { echo "il/prof_values.ssa: FAIL with MIR alone"; fail=1; }
for e in "QBEMIR_TIERUP=0" "QBEMIR_TIERUP=1" "QBEMIR_TIERUP=20" "QBEMIR_TIERUP=100" "QBEMIR_TIERUP=3000" \
         "QBEMIR_TIERUP=100 QBEMIR_TIERINLINE=1000" "QBEMIR_TIERUP=100 QBEMIR_TIERINLINE=0" "QBEMIR_TIERUP=100 QBEMIR_TIERVALUES=0" \
         "QBEMIR_TIERUP=100 QBEMIR_TIERVALUES=" "QBEMIR_TIERBG=1 QBEMIR_TIERUP=100"; do
  case $e in *TIERVALUES*) ;; *) e="$e QBEMIR_TIERVALUES=1" ;; esac
  # shellcheck disable=SC2086
  env $e "${x[@]}" "$run" --sljit --time "$root/tests/qbe-mir/il/prof_values.ssa" > "$tmp/got" 2> "$tmp/err"
  n=$(sed -n 's/.*profile: .* \([0-9]*\) versions.*/\1/p' "$tmp/err")
  want=any
  case $e in *"TIERUP=0 "*|*"TIERUP=1 "*|*TIERVALUES=0*|*TIERVALUES=) want=none ;; *TIERBG*) ;; *) want=some ;; esac
  if { case $want in some) [ "${n:-0}" -gt 0 ] ;; none) [ "${n:-0}" -eq 0 ] ;; esac; } && cmp -s "$tmp/got" "$tmp/want"; then
    echo "il/prof_values.ssa with $e: as MIR's (${n:-0} versions for an argument's value)"
  else echo "il/prof_values.ssa with $e: FAIL (${n:-0} versions, $want expected)"; diff "$tmp/got" "$tmp/want" | head -5; fail=1; fi
done

${CC:-cc} -O2 -I "$root/tools/qbe-mir" "$d/bench.c" "$lib" -rdynamic -ldl -lm -lpthread -o "$tmp/bench" || exit 1
for t in 1 100 3000; do
  b=$("${x[@]}" "$tmp/bench" O2 1 "$d/prof-kernels.ssa" -- kvalue 200 | sed 's/.* = \([-0-9]*\) in .*/\1/')
  out=$(QBEMIR_TIERVALUES=1 QBEMIR_TIERUP=$t "${x[@]}" "$tmp/bench" sljit 1 "$d/prof-kernels.ssa" -- kvalue 200)
  a=$(sed 's/.* = \([-0-9]*\) in .*/\1/' <<<"$out")
  n=$(sed -n 's/.*(profile: .* \([0-9]*\) versions.*/\1/p' <<<"$out")
  if [ -n "$a" ] && [ "$a" = "$b" ] && { [ $t = 1 ] || [ "${n:-0}" -gt 0 ]; }; then echo "kvalue at $t: $a (${n:-0} versions; as MIR's)"
  else echo "kvalue at $t: FAIL (tiered $a, ${n:-0} versions; MIR $b)"; fail=1; fi
done
for fa in "kvirt 300" "kfnptr 300"; do
  # shellcheck disable=SC2086
  b=$("${x[@]}" "$tmp/bench" O2 1 "$d/prof-kernels.ssa" -- $fa | sed 's/.* = \([-0-9]*\) in .*/\1/')
  for t in 1 1000 20000; do   # (at a small count a site has too few calls for its misses)
    # shellcheck disable=SC2086
    out=$(QBEMIR_TIERUP=$t "${x[@]}" "$tmp/bench" sljit 1 "$d/prof-kernels.ssa" -- $fa)
    a=$(sed 's/.* = \([-0-9]*\) in .*/\1/' <<<"$out")
    n=$(sed -n 's/.*(profile: .* \([0-9]*\) indirect calls test.*/\1/p' <<<"$out")
    # (with QBEMIR_OSR=1 in the environment the caller's frame may go over to a continuation that inlines the function
    # with the site before that one has a profile: the result is checked, the split is not required)
    if [ -n "$a" ] && [ "$a" = "$b" ] && { [ $t = 1 ] || [ -n "${QBEMIR_OSR:-}" ] || [ "${n:-0}" -gt 0 ]; }; then echo "${fa% *} at $t: $a (${n:-0} indirect calls test for their target; as MIR's)"
    else echo "${fa% *} at $t: FAIL (tiered $a, ${n:-0} indirect calls split; MIR $b)"; fail=1; fi
  done
done
for fa in "kinl 30" "kinlrows 30" "kinl2 30" "kpfib 20"; do
  # shellcheck disable=SC2086
  b=$("${x[@]}" "$tmp/bench" O2 1 "$d/prof-kernels.ssa" -- $fa | sed 's/.* = \([-0-9]*\) in .*/\1/')
  for t in 1 2 100; do
    # shellcheck disable=SC2086
    out=$(QBEMIR_TIERUP=$t "${x[@]}" "$tmp/bench" sljit 1 "$d/prof-kernels.ssa" -- $fa)
    a=$(sed 's/.* = \([-0-9]*\) in .*/\1/' <<<"$out")
    n=$(sed -n 's/.*(profile: \([0-9]*\) calls inlined.*/\1/p' <<<"$out")
    if [ -n "$a" ] && [ "$a" = "$b" ] && [ "${n:-0}" -gt 0 ]; then echo "${fa% *} at $t: $a ($n calls inlined; as MIR's)"
    else echo "${fa% *} at $t: FAIL (tiered $a, ${n:-0} calls inlined; MIR $b)"; fail=1; fi
  done
done

# exceptions through frames with inlined callees, and racing tier-ups, every callee the rules allow inlined
${CXX:-g++} -O2 -I "$root/tools/qbe-mir" "$d/eh-host.cpp" "$lib" -rdynamic -ldl -lm -lpthread -o "$tmp/eh-host" || exit 1
${CXX:-g++} -O2 -I "$root/tools/qbe-mir" "$d/tier-host.cpp" "$lib" -rdynamic -ldl -lm -lpthread -o "$tmp/tier-host" || exit 1
for t in 1 2 500; do
  if QBEMIR_TIERINLINE=1000 QBEMIR_TIERUP=$t "${x[@]}" "$tmp/eh-host" "$d/eh.ssa" sljit > /dev/null; then echo "exceptions, every callee inlined, at $t: ok"
  else echo "exceptions, every callee inlined, at $t: FAIL"; fail=1; fi
done
for e in "QBEMIR_TIERUP=1" "QBEMIR_TIERUP=5" "QBEMIR_TIERUP=100" "QBEMIR_TIERBG=1 QBEMIR_TIERUP=5"; do
  # shellcheck disable=SC2086
  if out=$(env QBEMIR_TIERINLINE=1000 $e "${x[@]}" "$tmp/tier-host" "$d/kernels.ssa" "$d/eh-tier.ssa" "$d/eh-pad-tier.ssa"); then echo "threads, every callee inlined, with $e: ok"
  else echo "threads, every callee inlined, with $e: FAIL: $out"; fail=1; fi
done

# the kernels in four threads: targets recorded and tier-ups made while other threads run the same functions
${CC:-cc} -O2 -I "$root/tools/qbe-mir" "$d/prof-host.c" "$lib" -rdynamic -ldl -lm -lpthread -o "$tmp/prof-host" || exit 1
for e in "QBEMIR_TIERUP=1" "QBEMIR_TIERUP=30" "QBEMIR_TIERUP=1000" "QBEMIR_TIERUP=30 QBEMIR_TIERINLINE=1000" \
         "QBEMIR_TIERBG=1 QBEMIR_TIERUP=30" "QBEMIR_TIERBG=1 QBEMIR_TIERUP=1000" \
         "QBEMIR_TIERVALUES=1 QBEMIR_TIERUP=30" "QBEMIR_TIERVALUES=1 QBEMIR_TIERUP=1000" "QBEMIR_TIERVALUES=1 QBEMIR_TIERBG=1 QBEMIR_TIERUP=30"; do
  # shellcheck disable=SC2086
  if out=$(env $e "${x[@]}" "$tmp/prof-host" "$d/prof-kernels.ssa"); then echo "threads with $e: ok: $out"
  else echo "threads with $e: FAIL: $out"; fail=1; fi
done

if [ "$bench" = "--bench" ]; then
  echo "the kernels (5 calls: all of them, the first, the best):"
  for fa in "kinl 20000" "kinlrows 20000" "kinl2 3000" "kpfib 32" "kvirt 20000" "kfnptr 20000" "kvalue 100000"; do
    # shellcheck disable=SC2086
    QBEMIR_TIERUP=0 "${x[@]}" "$tmp/bench" sljit 1 "$d/prof-kernels.ssa" -- $fa 5 | sed 's/.*MIR)  /  sljit alone:         /'
    # shellcheck disable=SC2086
    env $PROFOFF "${x[@]}" "$tmp/bench" sljit 1 "$d/prof-kernels.ssa" -- $fa 5 | sed 's/.*MIR)  /  tiered, no profile:  /'
    # shellcheck disable=SC2086
    "${x[@]}" "$tmp/bench" sljit 1 "$d/prof-kernels.ssa" -- $fa 5 | sed 's/.*MIR)  /  tiered:              /'
    # shellcheck disable=SC2086
    [ "${fa% *}" != kvalue ] || QBEMIR_TIERVALUES=1 "${x[@]}" "$tmp/bench" sljit 1 "$d/prof-kernels.ssa" -- $fa 5 | sed 's/.*MIR)  /  tiered, with values: /'
    # shellcheck disable=SC2086
    "${x[@]}" "$tmp/bench" O2 1 "$d/prof-kernels.ssa" -- $fa 5 | sed 's/.* ms  k/  MIR alone:           k/'
  done
  if command -v valgrind > /dev/null; then
    # instructions of one more call: a run of 3 calls less a run of 2 (the tier-ups are in the first)
    ir() {
      # shellcheck disable=SC2086
      env $1 valgrind --tool=callgrind --callgrind-out-file="$tmp/cg" "$tmp/bench" $2 1 "$d/$3.ssa" -- $4 $5 2>&1 |
        sed -n 's/.*Collected : \([0-9]*\).*/\1/p'
    }
    echo "instructions of a call after the tier-ups, in millions (callgrind): sljit alone, tiered without the profile, with inlining, and the call targets (the default), and the values (QBEMIR_TIERVALUES=1), MIR alone"
    for fa in "kernels kdot 500" "kernels kmatmul 5" "kernels kcollatz 20" "kernels kfib 27" \
              "prof-kernels kinl 2000" "prof-kernels kinlrows 2000" "prof-kernels kinl2 300" "prof-kernels kpfib 27" \
              "prof-kernels kvirt 2000" "prof-kernels kfnptr 2000" "prof-kernels kvalue 20000"; do
      f=${fa%% *} ka=${fa#* }
      line=$(printf '  %-15s' "${ka% *}(${ka#* })")
      for m in "QBEMIR_TIERUP=0 sljit" "$PROFOFF sljit" "QBEMIR_TIERDEVIRT=0 QBEMIR_TIERVALUES=0 sljit" "QBEMIR_TIERVALUES=0 sljit" \
               "QBEMIR_TIERVALUES=1 sljit" "QBEMIR_TIERINLINE= O2"; do
        a=$(ir "${m% *}" "${m##* }" "$f" "$ka" 3); b=$(ir "${m% *}" "${m##* }" "$f" "$ka" 2)
        line="$line $(awk -v a="$a" -v b="$b" 'BEGIN { printf "%8.2f", (a - b) / 1e6 }')"
      done
      echo "$line"
    done
  fi
fi
[ $fail -eq 0 ]
