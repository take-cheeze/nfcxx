#!/usr/bin/env bash
# A Rust program built by mrustc runs when its monomir dump goes through nfcxx's monomir route
# (monomir-to-pathb -> pathb-qbe, scripts/mrustc-monomir.sh). The standard library is mrustc's
# gcc-built one. Needs scripts/setup-mrustc.sh first. See docs/notes/mrustc-monomir.md.
cd "$(dirname "$0")/../.."
root=$PWD
tmp=$(mktemp -d)
# (with caches, the base for the next link can still be in the making there)
trap 'rm -rf "$tmp" 2>/dev/null || { sleep 2; rm -rf "$tmp"; }' EXIT
# --session treats successive fixtures as edits of one file. No object
# cache is required, so every edit can exercise the same compiler parent. A build with no cache leaves the session's
# worker out (session_leave in the driver) unless the SSA step is asked for in Ruby, as here: its memo is what this checks.
if [[ ${1:-} == --session ]]; then
  touch "$tmp/main.rs"
  coproc COMPILER { NFCXX_PATHB_SSA_BUILD_BACKEND=ruby NFCXX_CACHE_LOG="$tmp/session.log" scripts/mrustc-session.rb "$tmp/main.rs" -o "$tmp/program"; }
  compiler_pid=$COMPILER_PID
  compile_test() {
    local reply
    cp "$1" "$tmp/main.rs" &&
      echo build >&"${COMPILER[1]}" &&
      read -r reply <&"${COMPILER[0]}" &&
      [[ $reply == ok ]] && mv "$tmp/program" "$2"
  }
elif [[ ${1:-} == --shared ]]; then
  # --shared: each fixture is a first build, with an empty cache directory, and takes the functions that an earlier fixture
  # had from the store of all programs (NFCXX_ASM_SHARED).
  export NFCXX_ASM_SHARED=$tmp/shared
  compile_test() {
    local log=$tmp/shared.log
    : >"$log"
    scripts/mrustc-monomir.sh --cache="$2.cache" --cache-log="$log" "$1" -o "$2" -O || return 1
    # (the entries are written beside the link)
    for _ in $(seq 100); do [ -d "$2.cache/mrustc/ssa" ] && [ ! -e "$2.cache/mrustc/filling" ] && break; sleep 0.05; done
    cat "$log" >>"$tmp/all.log"
  }
else
  compile_test() { scripts/mrustc-monomir.sh "$1" -o "$2"; }
fi

pass=0; fail=0
ok() { echo "ok   $1"; pass=$((pass + 1)); }
bad() { echo "FAIL $1: $2"; fail=$((fail + 1)); }

# check NAME SOURCE EXPECTED: the program builds with scripts/mrustc-monomir.sh, runs, and prints EXPECTED
check() {
  local name=$1 src=$2 want=$3 got rc
  if ! compile_test "$src" "$tmp/$name" > "$tmp/$name.log" 2>&1; then
    bad "$name" "build: $(tail -3 "$tmp/$name.log" | tr '\n' ' ')"; return
  fi
  got=$("$tmp/$name" 2>&1); rc=$?
  if [ $rc -ne 0 ] || [ "$got" != "$want" ]; then bad "$name" "exit $rc, output '$got'"; return; fi
  ok "$name"
}

check hello tests/mrustc/hello.rs "Hello, world!"
check switch_value tests/mrustc/switch_value.rs $'10\n20\n30\n30\n1 2 3 4\n1 2 3 4'
check vec_sum tests/mrustc/vec_sum.rs "55 10"
check fn_items tests/mrustc/fn_items.rs "$(< tests/mrustc/fn_items.want)"
check const_eval tests/mrustc/const_eval.rs "$(< tests/mrustc/const_eval.want)"

# Runtime checks: threads and atomics, file I/O, a child process, a hash map, float formatting,
# and 128-bit integers, then the clock, loopback networking, a signal handler, dynamic loading, and checked arithmetic.
check threads tests/mrustc/threads.rs "4000 6 [0, 10, 20, 30]"
check spin_wait tests/mrustc/spin_wait.rs "woke true"
check fsio tests/mrustc/fsio.rs $'"hello file\\nline two\\n" 20
true'
check proc tests/mrustc/proc.rs $'0 "from child\\n"'
check hashing tests/mrustc/hashing.rs "1000 332833500 Some(961)"
check single_variant tests/mrustc/single_variant.rs "11"
check const_enum tests/mrustc/const_enum.rs "2 3 0"
check iterator_steps tests/mrustc/iterator_steps.rs "8 Some(3)"
check iterator_bound tests/mrustc/iterator_bound.rs $'9\n4\n[0a, 0f, ff]'
check rounding tests/mrustc/rounding.rs $'2 2 3 3\n4 4 4 4\n-2 -2 -3 -3\n-4 -4 -4 -4\n0.125 0.125'
check fn_item_slot tests/mrustc/fn_item_slot.rs '25 170 -493 -252'
check floats tests/mrustc/floats.rs $'0.3333333333333333 10 0.30000000000000004 1.23456789e5\n3.142 1.4142135623730951'
check i128 tests/mrustc/i128.rs "3626777458843887524118525 -170141183460469231731687303715884105727 18446744073709551615"
check time tests/mrustc/time.rs $'slept at least 30ms: true\nunder 5s: true\nmonotonic: true\nafter 2020: true\n1 500 1500\n2.5ms 42ns\n1\n10'
check net tests/mrustc/net.rs $'loopback: true\ntcp reply: pong:ping\npeer loopback: true\nudp: datagram from loopback: true\nrefused: ConnectionRefused'
check signals tests/mrustc/signals.rs "hits 20"
check dlopen tests/mrustc/dlopen.rs $'strlen via dlsym: 5\nopened libm: true\ncos(0) = 1\nclosed: true\nmissing is null: true\nerror names the library: true'
check atomic_ptr tests/mrustc/atomic_ptr.rs "ok"
check atomics tests/mrustc/atomics.rs $'5 9\nOk(-3) Err(7)\n250 4 3\nfalse true\n18446744073709551614 18446744073709551612\n40000\n[15, 14, 13, 12]'
check checked tests/mrustc/checked.rs $'None\nSome(12)\nNone\nNone\nNone\nNone\nNone\nSome(200)\nNone\nNone\nNone\nNone\nNone\nSome(170141183460469231731687303715884105728)\nNone\n(127, false)\n(0, true)\n(-2147483648, true)\n-2147483648 246\n-32768 255\nSome(16384)\n3486784401 20'
check wide tests/mrustc/wide.rs $'1311768467463790320 2546374083900298872 338858963556040420521343465712759965816\n-24305883351495604533098186245126300818 -1 -1073741824\nNone (316084509717671728598658452612290545783, false)\nNone Some(170141183460469231731687303715884105727)\n316084509717671728598658452612290545783 170141183460469231731687303715884105727 170141183460469231731687303715884105726\n579bde022446688aaccef102468acf13 22ab33bc4091a2b3c4d5e6f78089119a 8877665544332211f0debc9a78563412 11ee66aa22cc44880f7b3d591e6a2c48\n123456789abcdef01122334455667788 30000000000000000000000000\n-2 1.5 -1.5 true true\n24197857203266735000000000000000000000 -170141180000000000000000000000000000000 30600 1 -200000000000000000000 170141183460469231731687303715884105729\n340282366920938463463374607431768211455 0 24197857203266734864716154819477665679 316084509717671728598658452612290545778\n-170141183460469231731687303715884105728 170141183460469231731687303715884105727 -170141183460469231731687303715884105722 170141183460469231731687303715884105722\n-1 1.5\n1 2 3\nLess true\n[104, 101, 108, 108, 111] 101\n58 3 3 126\n128 128 27 100 64'
check loop_ops tests/mrustc/loop_ops.rs $'0 1785168781326738051\n15 18446744073709551601\n63412811 113113259'
check widen tests/mrustc/widen.rs $'2147450751\n2147516541'
check bits tests/mrustc/bits.rs $'34567812 81234567 f0123456789abcde fff7\n78563412 efcdab8967452301 feff ab\n1e6a2c48 f7b3d591e6a2c480 80\n[1, 2, 1, 2, 3, 4, 5, 6]\n[1, 127, 127, 127, 3, 4, 5, 6]\n[0, 0, 0, 9] 9\ntrue false\n16 [1, 2, 13, 4] [5, 6]\ntrue false true x\n["ab"] ["x", "yz", "w"]'
check strmatch tests/mrustc/strmatch.rs $'[1, 2, 3, 0, 0]\n[0, 49, 0, 49, 50] ["ςx", ""]'
check dst tests/mrustc/dst.rs $'[104, 101, 108, 108, 111] "abc" 7 3\n8 2 8 4\n16 8 5\nzst 0'
check niche tests/mrustc/niche.rs $'Some(Some(true)) None Some(None) Some(Some(false))\ngroup 3 true alt 2 none\n[13, 110, 211, 0]'
check format_padding tests/mrustc/format_padding.rs $'key-0 0x000000000000000000\nkey-10 0x00000000000000000a\nkey-1000 0x0000000000000003e8\nkey-18446744073709551615 0x00ffffffffffffffff'
check trailing_zeros tests/mrustc/trailing_zeros.rs "ok"
check backward_offset tests/mrustc/backward_offset.rs "ok"
check nested_drop tests/mrustc/nested_drop.rs "123451234"
check partial_enum_drop tests/mrustc/partial_enum_drop.rs "$(< tests/mrustc/partial_enum_drop.want)"
check box_move tests/mrustc/box_move.rs "$(< tests/mrustc/box_move.want)"
check loop_drop_flags tests/mrustc/loop_drop_flags.rs "$(< tests/mrustc/loop_drop_flags.want)"
check known_bytes tests/mrustc/known_bytes.rs "6313666636452162 30671940271206747"
check cross_bounds tests/mrustc/cross_bounds.rs "257992000"
check unsigned_bounds tests/mrustc/unsigned_bounds.rs "70778610"
check aggregate_return tests/mrustc/aggregate_return.rs "2000003999994"
check shared_load tests/mrustc/shared_load.rs "166676166825500000"
check word_clear tests/mrustc/word_clear.rs "ok"
check range_push tests/mrustc/range_push.rs "ok"
check slice_reduction tests/mrustc/slice_reduction.rs "ok"
if scripts/mrustc-monomir.sh -O tests/mrustc/masked_sum.rs -o "$tmp/masked_sum" &&
   [[ $("$tmp/masked_sum") == ok ]]; then
  ok masked_sum
else
  bad masked_sum "optimized slice reduction"
fi
# Inline assembly. rustc prints the same for the two that it takes (asm.rs has two operands in one register).
check asm tests/mrustc/asm.rs "42 0xf2 false true (3, 4) true false 5 6"
check asm_forms tests/mrustc/asm_forms.rs $'(305419896, 2596069104) 0xab12\n(0, 7) (2.5, 1.5, 4608308318706860032)\n47 88 (77, 42)\n4294967301 0 true\n16 27 [10, 1000] 0x10f69981046f408f'
if compile_test tests/mrustc/asm_edges.rs "$tmp/asm_edges" >"$tmp/asm.log" 2>&1; then
  asm_rc=0
  asm_out=$("$tmp/asm_edges") || asm_rc=$?
  if [ "$asm_rc" = 17 ] && [ "$asm_out" = $'40 640 ab\n26\ntrue true\n26\n99 1\ntrue\ntrue' ]; then
    ok asm_edges
  else
    bad asm_edges "exit $asm_rc, output '$asm_out'"
  fi
else
  bad asm_edges "build: $(tail -2 "$tmp/asm.log" | tr '\n' ' ')"
fi
check asm_vectors tests/mrustc/asm_vectors.rs $'[2, 4, 6, 4294967294] [10.5, 20.5, 30.5, 40.5] 10.5\n42 (304, 22) 5\ntrue'
# An operand that is not translated (a mask register): the build says so, and the program stops there and prints no wrong
# result.
cat >"$tmp/asm_mask.rs" <<'EOF'
use std::arch::asm;
#[inline(never)]
fn mask(x: u16) -> u32 { let r: u32; unsafe { asm!("kmovw {0:e}, {1}", out(reg) r, in(kreg) x) }; r }
fn main() { println!("{}", mask(3)); }
EOF
if scripts/mrustc-monomir.sh "$tmp/asm_mask.rs" -o "$tmp/asm_mask" 2>"$tmp/asm.log" && grep -q 'not translated: asm!' "$tmp/asm.log"; then
  asm_rc=0
  asm_out=$( ("$tmp/asm_mask") 2>/dev/null) || asm_rc=$?
  if [ "$asm_rc" = 134 ] && [ -z "$asm_out" ]; then ok asm_mask; else bad asm_mask "exit $asm_rc, output '$asm_out'"; fi
else
  bad asm_mask "the build did not report it: $(tail -2 "$tmp/asm.log" | tr '\n' ' ')"
fi
check spinrw tests/mrustc/spinrw.rs $'[Some(3), Some(0), Some(2), Some(0), Some(1), Some(0), None, Some(0)] None 0\n[Some(6), Some(5), Some(7), None, None] 0 0'

if [[ -n ${compiler_pid:-} ]]; then
  writer=${COMPILER[1]}
  exec {writer}>&-
  wait "$compiler_pid" || bad session "compiler exited unexpectedly"
  [ "$(grep -c '^mrustc-backend ' "$tmp/session.log")" -ge 40 ] || bad session "the builds did not go through the worker"
fi
if [[ ${1:-} == --shared ]]; then
  # (the parts of the compiled step took them: the Ruby step, which appends restored text itself, logs what it does)
  hits=$(sed -n 's/^mrustc-asm hits=\([0-9]*\) .*/\1/p' "$tmp/all.log" | awk '{ n += $1 } END { print n + 0 }')
  ruby=$(grep -c '^mrustc-asm-emit ' "$tmp/all.log")
  again=$(cat "$tmp"/*.log | grep -c 'compiling again without the assembly cache')
  echo "shared: $hits functions of other programs, $ruby builds by the Ruby step"
  [ "$hits" -ge 1000 ] && [ "$ruby" = 0 ] && [ "$again" = 0 ] || bad shared "hits $hits, Ruby $ruby, compiled again $again"
fi
echo "pass $pass fail $fail"
[ $fail -eq 0 ]
