#!/usr/bin/env bash
# scripts/ptxas-occupancy.rb's choice of a register cap, with a stand-in for ptxas that reports the registers a comment in the PTX names
# (or the cap, and spills when the comment says that it does below some count). Needs no CUDA toolkit.
set -u
cd "$(dirname "$0")" || exit 2
root=$(cd ../../.. && pwd)
out=$(mktemp -d); trap 'rm -rf "$out"' EXIT
cat > "$out/ptxas" <<'P'
#!/usr/bin/env bash
for a in "$@"; do case $a in *.ptx) in=$a;; esac; done
while [ $# -gt 0 ]; do [ "$1" = -o ] && o=$2; shift; done
read -r _ regs least < <(grep '^//regs' "$in")
cap=$(sed -n 's/^\.maxnreg //p' "$in"); spill=0
if [ -n "$cap" ]; then regs=$cap; [ "$cap" -lt "$least" ] && spill=16; fi
echo "ptxas info    : Compiling entry function 'k' for 'sm_120'"
echo "ptxas info    : Used $regs registers, used 0 predicates, 0 bytes cmem[0]"
echo "ptxas info    : Function properties for k"
echo "    0 bytes stack frame, $spill bytes spill stores, 0 bytes spill loads"
echo "$regs" > "$o"
P
chmod +x "$out/ptxas"
fail=0
check() {  # check THREADS REGISTERS FEWEST-WITHOUT-SPILLING WANT WHY
  printf '//regs %s %s\n.version 8.0\n.visible .entry k(\n  .param .u64 p\n)\n.maxntid %s, 1, 1\n{\n  ret;\n}\n' "$2" "$3" "$1" > "$out/k.ptx"
  "${RUBY:-ruby}" "$root/scripts/ptxas-occupancy.rb" "$out/ptxas" -arch=sm_120 "$out/k.ptx" -o "$out/k.cubin" 2> "$out/err"
  local got; got=$(cat "$out/k.cubin")
  if [ "$got" = "$4" ]; then echo "ok   $1 threads, $2 registers: $got ($5)"; else echo "FAIL $1 threads, $2 registers: $got, want $4 ($5)"; fail=1; fi
}
check 32 114 90 96 "a fifth warp in each partition"
check 32 114 100 114 "96 spills"
check 32 96 40 96 "20 of 48 warps: the next step, 80, gives a fifth more blocks and is two steps away"
check 32 136 40 128 "one step: 12 to 16 warps"
check 32 160 40 128 "a fifth of the registers for a third more blocks"
check 32 168 40 168 "too far"
check 128 88 40 80 "5 to 6 blocks"
check 128 96 40 96 "5 to 6 blocks, two steps"
check 128 80 40 80 "half the warps"
exit $fail
