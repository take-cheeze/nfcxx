#!/usr/bin/env bash
# AddressSanitizer (nfcxx -fsanitize=address; docs/notes/asan.md, asan-plan.md). The backend is $ASAN_BACKEND (gcc, the
# default; pathb: the SSA emitter's __asan_load/store calls and stack redzones, milestones 1 to 4, 6 and use after return of the plan,
# and tests/asan/pathb-pending.txt names the cases it does not detect yet). --backend=qbe is refused (checked below).
# Other sanitizers are refused.
#
#   tests/asan/cases/*.cpp  with a `// ASAN: text` line: the program must be killed by asan (exit 1 from the runtime's
#                           default abort_on_error=0) and the report on stderr must contain `text`;
#                           with `// CLEAN`: the program must exit 0 with no report.
#                           `// ASAN-OPTIONS: opts` sets ASAN_OPTIONS for that program (LeakSanitizer is off by default
#                           here: ptrace-restricted containers cannot run it, so leak.cpp turns it on and reports SKIP
#                           when LeakSanitizer itself says it cannot work).
#   Without -fsanitize=address the same erroneous programs must not report anything (the flag is what switches it on).
cd "$(dirname "$0")/../.."
root=$PWD; nfcxx=$root/nfcxx
B=${ASAN_BACKEND:-gcc}
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
pass=0; fail=0; skip=0
ok() { echo "ok   $1"; pass=$((pass + 1)); }
bad() { echo "FAIL $1: $2"; fail=$((fail + 1)); }

for f in tests/asan/cases/*.cpp tests/asan/cases/*.c; do
  n=$(basename "$f"); n=${n%.*}
  want=$(sed -n 's,^// ASAN: *\(.*\),\1,p' "$f" | head -1)
  # Path B may word the same error differently from gcc
  # (`// ASAN-PATHB: text`: a C VLA is a heap block there, not a stack object)
  if [ "$B" != gcc ]; then
    alt=$(sed -n "s,^// ASAN-$(echo "$B" | tr a-z A-Z): *\([^ ]*\).*,\1,p" "$f" | head -1); [ -z "$alt" ] || want=$alt
  fi
  if [ "$B" = pathb ] && why=$(grep -E "^$n +" tests/asan/pathb-pending.txt); then
    echo "SKIP $n (Path B: ${why#$n })"; skip=$((skip + 1)); continue
  fi
  opts=$(sed -n 's,^// ASAN-OPTIONS: *\(.*\),\1,p' "$f" | head -1)
  only=$(sed -n 's,^// ASAN-ONLY: *\([a-z]*\).*,\1,p' "$f" | head -1)
  if [ -n "$only" ] && [ "$only" != "$B" ]; then echo "SKIP $n (needs the $only backend)"; skip=$((skip + 1)); continue; fi
  if ! "$nfcxx" --backend=$B -fsanitize=address -g "$f" -o "$tmp/$n" 2>"$tmp/err"; then bad "$n" "compile: $(head -3 "$tmp/err" | tr '\n' ' ')"; continue; fi
  ASAN_OPTIONS="detect_leaks=0:${opts}" "$tmp/$n" >"$tmp/out" 2>"$tmp/rep"; rc=$?
  if [ -n "$want" ]; then
    if grep -q "LeakSanitizer has encountered a fatal error\|LeakSanitizer does not work under ptrace" "$tmp/rep"; then
      echo "SKIP $n (LeakSanitizer cannot run here)"; skip=$((skip + 1)); continue
    fi
    if [ $rc -eq 0 ]; then bad "$n" "ran to completion, asan reported nothing"
    elif ! grep -q "AddressSanitizer\|LeakSanitizer" "$tmp/rep"; then bad "$n" "exit $rc without an asan report: $(head -2 "$tmp/rep" | tr '\n' ' ')"
    elif ! grep -qF -- "$want" "$tmp/rep"; then bad "$n" "report lacks '$want': $(grep -m1 'ERROR' "$tmp/rep")"
    else ok "$n"; fi
  else
    if grep -q "LeakSanitizer has encountered a fatal error\|LeakSanitizer does not work under ptrace" "$tmp/rep"; then
      echo "SKIP $n (LeakSanitizer cannot run here)"; skip=$((skip + 1)); continue
    fi
    if [ $rc -ne 0 ] || grep -q Sanitizer "$tmp/rep"; then bad "$n" "exit $rc: $(head -3 "$tmp/rep" | tr '\n' ' ')"; else ok "$n"; fi
  fi
done

# address in a list with other checks: both report, in either order
printf 'int main(int c, char **) { int *p = new int[3]; return p[c + 2]; }\n' >"$tmp/both_a.cpp"
printf 'int main(int c, char **) { int m = 2147483647; m += c; return m > 0; }\n' >"$tmp/both_u.cpp"
for l in address,undefined undefined,address; do
  if "$nfcxx" --backend=$B -fsanitize=$l "$tmp/both_a.cpp" -o "$tmp/both_a" 2>"$tmp/err" && "$nfcxx" --backend=$B -fsanitize=$l "$tmp/both_u.cpp" -o "$tmp/both_u" 2>"$tmp/err"; then
    ASAN_OPTIONS=detect_leaks=0 "$tmp/both_a" >/dev/null 2>"$tmp/rep"
    { "$tmp/both_u"; } >/dev/null 2>&1; rc=$?
    if grep -q "heap-buffer-overflow" "$tmp/rep" && [ $rc -gt 1 ]; then ok "-fsanitize=$l"; else bad "-fsanitize=$l" "overflow exit $rc: $(head -2 "$tmp/rep" | tr '\n' ' ')"; fi
  else bad "-fsanitize=$l" "compile: $(head -1 "$tmp/err")"; fi
done

# The report names the source line of the faulting access (gcc: EDG #line directives).
if true; then
  "$nfcxx" --backend=gcc -fsanitize=address -g tests/asan/cases/heap_overflow.cpp -o "$tmp/h" 2>/dev/null
  "$tmp/h" 2>"$tmp/rep" >/dev/null
  if grep -q "heap_overflow.cpp:5" "$tmp/rep"; then ok "report has the C++ source line"; else bad "report has the C++ source line" "$(grep -m3 '#[0-9]' "$tmp/rep" | tr '\n' ' ')"; fi
fi

# Path B: the report names the source line too (the IR's (loc ...) lines become QBE dbgfile/dbgloc, so the object has a line table).
# It does not depend on -g.
if [ "$B" = pathb ]; then
  "$nfcxx" --backend=pathb -fsanitize=address tests/asan/cases/heap_overflow.cpp -o "$tmp/pl" 2>/dev/null
  "$tmp/pl" 2>"$tmp/rep" >/dev/null
  if grep -q "in main .*heap_overflow.cpp:5" "$tmp/rep"; then ok "Path B report has the C++ source line"; else bad "Path B report has the C++ source line" "$(grep -m3 '#[0-9]' "$tmp/rep" | tr '\n' ' ')"; fi
fi

# Same program without the flag: nothing is reported (the read is of valid-looking heap memory)
"$nfcxx" --backend=$B tests/asan/cases/heap_overflow.cpp -o "$tmp/plain" 2>/dev/null
"$tmp/plain" >/dev/null 2>"$tmp/rep"; if ! grep -q Sanitizer "$tmp/rep"; then ok "no report without the flag"; else bad "no report without the flag" "$(head -2 "$tmp/rep")"; fi

# -fno-sanitize=address after -fsanitize=address turns it off
"$nfcxx" -fsanitize=address -fno-sanitize=address --backend=$B tests/asan/cases/heap_overflow.cpp -o "$tmp/off" 2>/dev/null
"$tmp/off" >/dev/null 2>"$tmp/rep"; if ! grep -q Sanitizer "$tmp/rep"; then ok "-fno-sanitize=address"; else bad "-fno-sanitize=address" "still instrumented"; fi

# Backend selection: with no --backend the default (Path B) is instrumented too.
# An explicit Path B (--backend=pathb, NFCXX_PATH=b) is instrumented as well. Other sanitizers are refused.
if env -u NFCXX_BACKEND "$nfcxx" -fsanitize=address tests/asan/cases/heap_overflow.cpp -o "$tmp/sw" 2>/dev/null \
   && ! "$tmp/sw" >/dev/null 2>"$tmp/rep" && grep -q AddressSanitizer "$tmp/rep"; then ok "default backend is instrumented"
else bad "default backend is instrumented" "no report"; fi
# These two need the Path B harness (scripts/setup-pathb.sh), which only the Path B run has: the gcc run skips them.
if [ "$B" = pathb ]; then
if env -u NFCXX_BACKEND "$nfcxx" -fsanitize=address --backend=pathb tests/asan/cases/heap_overflow.cpp -o "$tmp/x" 2>"$tmp/err" \
   && ! "$tmp/x" >/dev/null 2>"$tmp/rep" && grep -q "heap-buffer-overflow" "$tmp/rep"; then ok "--backend=pathb is instrumented"
else bad "--backend=pathb is instrumented" "$(head -2 "$tmp/err" "$tmp/rep" | tr '\n' ' ')"; fi
if env -u NFCXX_BACKEND NFCXX_PATH=b "$nfcxx" -fsanitize=address tests/asan/cases/heap_overflow.cpp -o "$tmp/x" 2>"$tmp/err" \
   && ! "$tmp/x" >/dev/null 2>"$tmp/rep" && grep -q "heap-buffer-overflow" "$tmp/rep"; then ok "NFCXX_PATH=b is instrumented"
else bad "NFCXX_PATH=b is instrumented" "$(head -2 "$tmp/err" "$tmp/rep" | tr '\n' ' ')"; fi
fi
# qbe (cproc) is gone: --backend=qbe is an unknown backend, so it is refused with asan too
if "$nfcxx" --backend=qbe -fsanitize=address tests/asan/cases/clean.cpp -o "$tmp/x" 2>"$tmp/err"; then bad "--backend=qbe is refused" "compiled"
elif grep -q "unknown backend" "$tmp/err"; then ok "--backend=qbe is refused"; else bad "--backend=qbe is refused" "$(head -2 "$tmp/err")"; fi
# -fsafe-pointers and -fsanitize=address both replace malloc: refused together
if "$nfcxx" -fsafe-pointers -fsanitize=address tests/asan/cases/clean.cpp -o "$tmp/x" 2>"$tmp/err"; then bad "-fsafe-pointers with asan refused" "compiled"
elif grep -q "replace malloc" "$tmp/err"; then ok "-fsafe-pointers with asan refused"; else bad "-fsafe-pointers with asan refused" "$(head -2 "$tmp/err")"; fi
# -fsanitize=undefined is accepted (the UBSan checks, Path B); an unknown check name is refused by the post-loop validation
if "$nfcxx" -fsanitize=undefined tests/asan/cases/clean.cpp -o "$tmp/x" 2>"$tmp/err"; then ok "-fsanitize=undefined accepted"; else bad "-fsanitize=undefined accepted" "$(head -2 "$tmp/err")"; fi
if "$nfcxx" -fsanitize=bogus tests/asan/cases/clean.cpp -o "$tmp/x" 2>"$tmp/err"; then bad "-fsanitize=bogus refused" "compiled"
elif grep -q "not supported" "$tmp/err"; then ok "-fsanitize=bogus refused"; else bad "-fsanitize=bogus refused" "$(head -2 "$tmp/err")"; fi

# Separate compilation: instrumented objects linked by a second command
"$nfcxx" --backend=$B -fsanitize=address -c tests/asan/cases/heap_overflow.cpp -o "$tmp/g.o" 2>/dev/null \
  && "$nfcxx" --backend=$B -fsanitize=address "$tmp/g.o" -o "$tmp/g" 2>"$tmp/err" && ! "$tmp/g" >/dev/null 2>"$tmp/rep" && grep -q heap-buffer-overflow "$tmp/rep" \
  && ok "-c then link" || bad "-c then link" "$(head -3 "$tmp/err" "$tmp/rep" 2>/dev/null | tr '\n' ' ')"

# A C input compiled with the C++ sources is instrumented as well
printf 'int cget(int *p, int i) { return p[i]; }\n' > "$tmp/c.c"
printf 'extern "C" int cget(int *, int);\n#include <cstdlib>\nint main(int argc, char **) { int *a = (int *)malloc(3 * sizeof(int)); return cget(a, 3 + argc); }\n' > "$tmp/m.cpp"
"$nfcxx" --backend=$B -fsanitize=address "$tmp/m.cpp" "$tmp/c.c" -o "$tmp/cm" 2>"$tmp/err" && ! "$tmp/cm" >/dev/null 2>"$tmp/rep" && grep -q "heap-buffer-overflow" "$tmp/rep" \
  && ok "C input instrumented" || bad "C input instrumented" "$(head -3 "$tmp/err" "$tmp/rep" 2>/dev/null | tr '\n' ' ')"

# C++ VLAs: EDG's live-allocation counter (tests/pathb-qbe/cases/vla_scope.cpp, exit code = wrong results) must hold with
# the runtime of lib/asan/nfcxx_vla_asan.c, which replaces EDG's allocator under this flag.
if "$nfcxx" --backend=$B -fsanitize=address tests/pathb-qbe/cases/vla_scope.cpp -o "$tmp/vs" 2>"$tmp/err" \
   && "$tmp/vs" >/dev/null 2>"$tmp/rep" && ! grep -q Sanitizer "$tmp/rep"; then ok "C++ VLA counts (vla_scope.cpp)"
else bad "C++ VLA counts (vla_scope.cpp)" "$(head -3 "$tmp/err" "$tmp/rep" 2>/dev/null | tr '\n' ' ')"; fi

echo "asan: $pass passed, $fail failed, $skip skipped"
[ $fail = 0 ]
