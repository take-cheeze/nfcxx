#!/usr/bin/env bash
# Path B's programs in process: tests/cases/*.cpp and tests/pathb-jit/cases/*.cpp, and the C programs with inline asm and frame addresses of
# tests/c, are made IL by nfcxx (NFCXX_PATH=b NFCXX_PATHB_IL=1), as lib/eval does, and run by build/pathb-jit/pathb-jit with libstdc++, libatomic and Path B's support library. The exit status is the one of `// EXPECT: N`.
#   tests/pathb-jit/cases.sh [-s K/N] [FILE...]   K/N: every Nth, from the Kth (0 is the first)
#   PATHB_JIT_ARCH: tests/pathb-jit/arch.sh; what has x86 instructions, or asks for the x86 processor's features, is x86-64's only, and some
#   need an nfcxx of the machine
#   PATHB_JIT_KEEP  a directory for each case's files
set -uo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root" || exit 2
. tests/pathb-jit/arch.sh
part=0/1
[ "${1:-}" = -s ] && { part=$2; shift 2; }
if [ $# -gt 0 ]; then files=("$@"); else
  files=(tests/cases/*.cpp tests/pathb-jit/cases/*.cpp tests/c/inline_asm_*.c tests/c/builtin_frame*.c tests/c/builtin_extract_return_addr.c tests/c/global_register_sp.c)
fi
out=${PATHB_JIT_KEEP:-$tmp}
one() {
  local f=$1 n d want flags got
  n=$(basename "$f") n=${n%.*} d=$out/$n
  grep -q '^// PATHB-SKIP:' "$f" && { echo "skip $n"; return; }
  if [ "$jitarch" != x86_64 ]; then
    case $n in inline_asm_*|asm_cfi_eh|cpu_supports) echo "skip $n: x86-64's"; return ;; esac
    grep -q '^// X86-ONLY:' "$f" && { echo "skip $n: x86-64's"; return; }
  fi
  [ "$jitos" = Linux ] || ! grep -q '^// MACOS-XFAIL-pathb:' "$f" || { echo "skip $n: not on macOS"; return; }
  # (libstdc++'s messages; and the library's variadic functions, called from its headers)
  [ "$jitos.$n" = Linux.eh_libstdcxx_throw ] || [ "$n" != eh_libstdcxx_throw ] || { echo "skip $n: Linux's"; return; }
  if [ "$jitos" != Darwin ] && [ ${#jitexec[@]} -gt 0 ]; then
    # nfcxx is the host's: its front end does not say which results AArch64 returns through x8, and its long double constants are
    # x87's. The vector helpers are the machine's GNU C++'s (scripts/pathb-cc.rb), but there is none for Mach-O here
    case $n in qbe_vector_intrinsics|qbe_fp_classify_flags_ld) echo "skip $n: the host's"; return ;; esac
    [ "$jitos" != Apple ] || case $n in vector_ops|vector_values) echo "skip $n: the host's"; return ;; esac
    [ "$jitarch.$n" = aarch64.eh_exception_ptr ] && { echo "skip $n: the host's"; return; }
  fi
  mkdir -p "$d"
  want=$(sed -n 's,^// EXPECT: *\(-*[0-9]*\).*,\1,p' "$f" | head -1)
  flags=$(sed -n 's,^// NFCXX-FLAGS: *,,p' "$f" | head -1)
  # shellcheck disable=SC2086
  env ${jitenv[@]+"${jitenv[@]}"} NFCXX_PATH=b NFCXX_PATHB_IL=1 ./nfcxx $flags -c "$f" -o "$d/$n.ssa" > "$d/err" 2>&1 || { echo "FAIL $n (nfcxx): $(head -1 "$d/err")"; return; }
  # (--slots: each exported function through a slot, pathb_jit_slots; --profile: with counts, one of which runs out at every third entry)
  # (--tier: each function is compiled again at its second entry, with what it calls inlined, pathb_jit_tier)
  # (--osr: each frame leaves its code for the function's continuation in the second round of a loop, pathb_jit_osr)
  # (--auto, --auto-thread: all of that by itself, pathb_jit_auto)
  for how in "" "--slots --profile 3" "--slots --profile 2 --tier 40" "--slots --profile 2 --tier 40 --osr 40" "--profile 3 --osr 0" "--auto --profile 3" "--auto-thread --profile 3"; do
    case "$n.$how" in builtin_frame_more.*--tier*|builtin_frame_more.*--osr*|builtin_frame_more.*--auto*) continue ;; esac
    case "$n.$how" in builtin_frame.*--auto*|builtin_extract_return_addr.*--auto*) continue ;; esac   # (a return address next to the function's: that is a stub's)
    [ "$n.$how" != "builtin_frame_more.--slots --profile 3" ] || continue   # (it knows how long a function's code is)
    # shellcheck disable=SC2086
    (cd "$d" && timeout 60 ${jitexec[@]+"${jitexec[@]}"} "$jit/pathb-jit" $how $libs -l "$jit/libnfcxxld.so" "$n.ssa" > out 2> jiterr)
    got=$?
    [ $((got & 255)) = $((want & 255)) ] || { echo "FAIL $n${how:+ ($how)}: $got, not $want: $(head -1 "$d/jiterr")"; return; }
  done
  echo "ok $n"
}
export -f one
libs="${jitlib[*]-} -l libstdc++.so.6 -l libatomic.so.1"
[ "$jitos" != Darwin ] || libs='-l /usr/lib/libc++.1.dylib'
export out jit jitarch jitos libs exec="${jitexec[*]-}" envs="${jitenv[*]-}"
i=0
for f in "${files[@]}"; do [ $((i++ % ${part#*/})) = "${part%/*}" ] && printf '%s\0' "$f"; done |
  xargs -0 -P "$(nproc)" -I{} bash -c 'read -r -a jitexec <<< "$exec"; read -r -a jitenv <<< "$envs"; one "$1"' _ {} > "$tmp/log"
grep '^FAIL' "$tmp/log"
echo "pathb-jit cases: $(grep -c '^ok ' "$tmp/log") passed, $(grep -c '^FAIL ' "$tmp/log") failed, $(grep -c '^skip ' "$tmp/log") skipped"
! grep -q '^FAIL ' "$tmp/log" && grep -q '^ok ' "$tmp/log"
