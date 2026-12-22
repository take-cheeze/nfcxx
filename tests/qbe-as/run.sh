#!/bin/bash
# tools/qbe-as, the x86-64 assembler: its objects against GNU as's (scripts/qbe-as-check.rb) for the sources in cases/, code
# paddings of every length, random sources, QBE's own tests and Path B's output; what it must refuse; and the driver's
# NFCXX_PATHB_AS. The last two need the Path B harness (scripts/setup-pathb.sh) and build/qbe.
#   tests/qbe-as/run.sh   (QBE_AS_FUZZ: random sources, default 1000; QBE_AS_SEED; JOBS)
repo=$(cd "$(dirname "$0")/../.." && pwd)
cd "$repo" || exit 1
if [ "$(uname -m)" != x86_64 ] || ! as --version 2>/dev/null | grep -q 'GNU assembler'; then
  echo "qbe-as: skipped (needs x86-64 GNU as)"; exit 0
fi
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
jobs=${JOBS:-$(nproc)}
bin=$(scripts/qbe-as.rb) || exit 1
fail=0
check() { # NAME FILE.s...: identical to GNU as's, none refused
  local name=$1; shift
  if out=$(scripts/qbe-as-check.rb "$@"); then echo "ok $name: $(tail -n 1 <<< "$out")"
  else echo "FAIL $name"; head -n 40 <<< "$out"; tail -n 1 <<< "$out"; fail=1; fi
}

check cases tests/qbe-as/cases/*.s
check "without relaxed GOT relocations" --as-opt=-mrelax-relocations=no tests/qbe-as/cases/*.s
check "--noexecstack" --as-opt=--noexecstack tests/qbe-as/cases/*.s
mkdir "$work/nops" "$work/qbe" "$work/pathb"
ruby -e '(4..10).each { |p| File.write("#{ARGV[0]}/#{p}.s", (1...(1 << p)).step(p > 7 ? 3 : 1).map { |n| "\t.p2align #{p}\n\t.skip #{n}, 0x90\n#{"\tret\n" if n % 5 == 0}" }.join + "\t.p2align #{p}\n") }' "$work/nops"
check paddings "$work"/nops/*.s
n=${QBE_AS_FUZZ:-1000}; seed=${QBE_AS_SEED:-1}
seq 0 $((jobs - 1)) | xargs -P "$jobs" -I{} sh -c "scripts/qbe-as-fuzz.rb '$work/fuzz/{}' $(((n + jobs - 1) / jobs)) \$(($seed * 1000 + {}))"
check "random sources" "$work"/fuzz/*/*.s

# what is not certain is refused with status 3 and no object
refused=0
while IFS= read -r l; do
  printf '%b\n' "$l" > "$work/r.s"; rm -f "$work/r.o"
  "$bin" -o "$work/r.o" "$work/r.s" 2> "$work/r.err"; rc=$?
  if [ $rc -ne 3 ] || [ -e "$work/r.o" ] || [ ! -s "$work/r.err" ]; then echo "FAIL not refused ($rc): $l"; fail=1; fi
  refused=$((refused + 1))
done <<'L'
\t.macro foo\n\tnop\n\t.endm
\tfrobnicate %eax
\tmovl %rax, %ecx
\tmovl $1, (%rax,%rsp)
\tadd $1, (%rax)
\tmovb $300, %al
\tmovq $x@foo, %rax
\t.quad a-b
\tjmp 1f
\t.cfi_def_cfa_offset 8
f:\t.cfi_startproc
a:\na:
\t.ascii "abc
\t.if 1\n\t.endif
\tnop junk, , 
\tjmp+ x
\t.quad
\t.size x, 4
x:\t.size x, 4\n\t.size x, 5
.data:
x:\tmovl %fs:x@tpoff, %eax
\t.section .rodata.cst8,"aM",@progbits,8\n\t.long 1
\t.file 1 "a.c"\n\t.data\n\t.loc 1 1\n\tnop
\tvcvtpd2ps (%rax), %xmm0
L
"$bin" --32 -o "$work/r.o" tests/qbe-as/cases/dwarf.s 2> /dev/null; [ $? -eq 3 ] || { echo "FAIL --32 is not refused"; fail=1; }
echo "ok refusals: $refused sources"

# the library: the command's objects, from a C host and 8 threads
if lib=$(ruby scripts/qbe-as.rb --lib) && "${CC:-cc}" -O1 -Wall -o "$work/lib" tests/qbe-as/lib.c -ldl -lpthread; then
  args=()
  for s in tests/qbe-as/cases/*.s; do
    o=$work/lib.$(basename "$s").o
    "$bin" -o "$o" "$s" && args+=("$s" "$o")
  done
  if [ ${#args[@]} -gt 0 ] && "$work/lib" "$lib" "${args[@]}"; then echo "ok library"; else echo "FAIL library"; fail=1; fi
  [ "$(nm -D --defined-only "$lib" | awk '{print $3}')" = qbe_as_object ] || { echo "FAIL the library exports more than qbe_as_object"; fail=1; }
else
  echo "FAIL library: not built"; fail=1
fi

if [ -x build/qbe/qbe ]; then
  for f in 3rd/qbe/test/*.ssa; do
    build/qbe/qbe -t amd64_sysv "$f" > "$work/qbe/$(basename "$f").s" 2> /dev/null || rm -f "$work/qbe/$(basename "$f").s"
  done
  check "QBE's tests" "$work"/qbe/*.s
else
  echo "qbe-as: no build/qbe/qbe: QBE's tests and Path B skipped"
fi

if [ -x build/qbe/qbe ] && [ -x "${PATHB_CPFE:-build/pathb/cmake/bin/cpfe}" ]; then
  ls tests/cases/*.cpp | awk 'NR % 8 == 0' | xargs -P "$jobs" -I{} sh -c \
    'b=$(basename {}); scripts/pathb-cc.rb --keep="$0/$b" $(expr "$b" : "qbe_e" > /dev/null && echo --pic) {} -o "$0/$b.o" > /dev/null 2>&1' "$work/pathb"
  check "Path B's output" "$work"/pathb/*/*.s

  # the driver: the objects are the same with both assemblers, also for a file that falls back
  cat > "$work/a.cc" <<'C'
#include <stdexcept>
#include <string>
#include <cstdio>
thread_local int count;
struct D { ~D() { count++; } };
int f(int i) { D d; if (i > 2) throw std::runtime_error("big " + std::to_string(i)); return i; }
int main() {
  int s = 0;
  for (int i = 0; i < 5; i++)
    try { s += f(i); } catch (const std::exception &e) { puts(e.what()); }
  printf("%d %d %g\n", s, count, s * 1.5);
}
C
  printf 'int f(int x) { __asm__(".macro foo\\nnop\\n.endm\\nfoo"); return x + 1; }\n' > "$work/m.cc"
  for t in a m; do
    for as in gas qbe-as; do
      NFCXX_PATHB_AS=$as scripts/pathb-cc.rb -c "$work/$t.cc" -o "$work/$t.$as.o" || { echo "FAIL $t with NFCXX_PATHB_AS=$as"; fail=1; }
    done
    cmp <(objdump -srd "$work/$t.gas.o" | tail -n +3) <(objdump -srd "$work/$t.qbe-as.o" | tail -n +3) || { echo "FAIL $t: the objects differ"; fail=1; }
  done
  "${CXX:-g++}" "$work/a.qbe-as.o" -o "$work/a" && [ "$("$work/a")" = "$(printf 'big 3\nbig 4\n3 5 4.5')" ] || { echo "FAIL the program"; fail=1; }
  # file-scope asm is taken too (its text has no NUL)
  printf '__asm__(".globl fs\\nfs: ret\\n");\nvoid fs(void);\nint g(void) { fs(); return 1; }\n' > "$work/fs.c"
  scripts/pathb-cc.rb --keep="$work/fs" -c "$work/fs.c" -o "$work/fs.o" && "$bin" -o "$work/fs2.o" "$work"/fs/*.s || { echo "FAIL file-scope asm"; fail=1; }
  NFCXX_PATHB_AS=other scripts/pathb-cc.rb -c "$work/a.cc" -o "$work/o.o" 2> /dev/null && { echo "FAIL an unknown NFCXX_PATHB_AS is taken"; fail=1; }
  [ $fail = 0 ] && echo "ok driver"
fi
[ $fail = 0 ] && echo "qbe-as: ok"
exit $fail
