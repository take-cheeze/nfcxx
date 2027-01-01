#!/usr/bin/env bash
# nfcast-rb's compiled tier (lib/ast/rb, docs/notes/nfcast-rb.md). The interpreter alone runs the lowering suite
# (MRBBC_BACKEND=nfcast-rb tests/mrbbc/lower/run.sh); this checks the tier against it:
#   - each value program of tests/mrbbc/lower gives the same output and status interpreted (NFCAST_RB_TIER=off), compiled
#     before its start (NFCAST_RB_TIER=sync, which fills the cache), from the cache (no interpreted call at all), and mixed:
#     switched to the compiled functions after 1, 3 and 10 interpreted calls (NFCAST_RB_SO_AFTER), so that interpreted
#     frames run below compiled ones and the other way round; and switched at the 1st and the 5th loop back-edge the
#     interpreter takes (NFCAST_RB_OSR_AFTER), so that the running call moves to compiled code (on-stack replacement). The
#     compiled object has every on-stack replacement entry the tier asks for (none fell back to the plain module);
#   - on-stack replacement in a program of loops (top level and methods; while, until, loop, each; objects, strings, a
#     raise rescued and an ensure after the switch), switched at many points, and in a background compile: the top-level
#     loop of the run that compiles moves to compiled code;
#   - the background compile: a program that starts interpreted switches to compiled functions while it runs, and leaves
#     its entry in the cache;
#   - the cache: one entry per IR, a directory another user could write to is refused (the program runs interpreted);
#   - several modules in one runtime, loaded at run time through the mruby API (multi.sh).
# NFCAST_RB_ONLY=PATTERN runs only the lower programs whose name matches the shell pattern. Exit 77 (skip) without mrbc_rb
# (Prism; run under bundle exec) or the mruby tool.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
# mrbc_rb, unless MRBC names another mrbc: the value programs are compiled up front by bin/mrbc_rb_batch (see "precompile")
mrbc_batch=
[ -z "${MRBC:-}" ] && mrbc_batch=$root/bc2cpp/tools/mrbc_rb/bin/mrbc_rb_batch
MRBC=${MRBC:-$root/bc2cpp/tools/mrbc_rb/bin/mrbc_rb}
export MRBC_FALLBACK=${MRBC_FALLBACK:-/nonexistent}
QBE=${QBE:-$(ruby "$root/scripts/pathb-cg.rb")}
if [ ! -x "$MRBC" ] || [ ! -x "$QBE" ] || [ ! -x "$root/build/mruby-tool/bin/mruby" ]; then
  echo "nfcast-rb: skipped (needs mrbc_rb, a code generator at $QBE and the mruby tool)"
  exit 77
fi
export QBE
work=$(mktemp -d "${TMPDIR:-/tmp}/nfcast-rb.XXXXXX")
trap 'rm -rf "$work"' EXIT
# the lowerer (tests/mrbbc/lower/build_lower.sh: the lowering suite's build, kept for the same sources) and the host (a
# copy of the build kept in build/nfcast-rb: scripts/nfcast-rb-build.rb --cached), at once
"$root/tests/mrbbc/lower/build_lower.sh" "$work/lower" &
lower_pid=$!
X=$work/nfcast-rb
ruby "$root/scripts/nfcast-rb-build.rb" --cached "$X" > /dev/null || exit 1
wait "$lower_pid" || exit 1
unset NFCAST_RB_TIER NFCAST_RB_TIER_AFTER NFCAST_RB_SO NFCAST_RB_SO_AFTER NFCAST_RB_OSR_AFTER NFCAST_RB_VERBOSE NFCAST_RB_STATS \
  NFCAST_RB_EMIT

lower() { # lower RB NAME: $work/NAME.ir (the RITE of a value program precompiled in $work/pre, else compiled here)
  if [ "$1" = "$root/tests/mrbbc/lower/$2.rb" ] && [ -s "$work/pre/$2.rite" ]; then
    mv "$work/pre/$2.rite" "$work/$2.rite"
  else
    "$MRBC" -o "$work/$2.rite" "$1" > /dev/null 2>&1
  fi || return
  # (a program that defines a core method again asks for it in its NAME.flags; the closed world refuses it otherwise)
  local redef=
  grep -qs -- --allow-core-redef "${1%.rb}.flags" && redef=--allow-core-redef
  # shellcheck disable=SC2086
  "$work/lower" --no-closed-consts $redef "$work/$2.rite" > "$work/$2.ir" 2> /dev/null
}

# one value program: every way of running it gives the interpreter's output and status
check_program() {
  local rb=$1 base out want ws got gs k so
  base=$(basename "$rb" .rb)
  out=$work/r_$base
  lower "$rb" "$base" || { echo "FAIL $base: lowering" > "$out"; return; }
  cd "$(dirname "$rb")" || return
  want=$(NFCAST_RB_TIER=off NFCAST_RB_PRINT_VALUE=1 "$X" "$work/$base.ir" 2>&1); ws=$?
  got=$(NFCAST_RB_CACHE=$work/cache_$base NFCAST_RB_TIER=sync NFCAST_RB_PRINT_VALUE=1 "$X" "$work/$base.ir" 2>&1); gs=$?
  if [ "$got" != "$want" ] || [ $gs != $ws ]; then echo "FAIL $base: sync compile gave [$got] ($gs), interpreted [$want] ($ws)" > "$out"; return; fi
  so=$(ls "$work/cache_$base"/*.so 2> /dev/null)
  [ -n "$so" ] || { echo "FAIL $base: sync compile left no cache entry" > "$out"; return; }
  got=$(NFCAST_RB_CACHE=$work/cache_$base NFCAST_RB_STATS=1 NFCAST_RB_PRINT_VALUE=1 "$X" "$work/$base.ir" 2> "$work/$base.stats"); gs=$?
  # the cached run: compiled from its start, so no module function is interpreted (stderr is the statistics line alone
  # unless the program writes to stderr)
  if ! grep -q '^nfcast-rb: 0 interpreted calls' "$work/$base.stats"; then
    echo "FAIL $base: the cached run interpreted: $(tail -n 1 "$work/$base.stats")" > "$out"; return
  fi
  got=$(NFCAST_RB_CACHE=$work/cache_$base NFCAST_RB_PRINT_VALUE=1 "$X" "$work/$base.ir" 2>&1); gs=$?
  if [ "$got" != "$want" ] || [ $gs != $ws ]; then echo "FAIL $base: the cached run gave [$got] ($gs), interpreted [$want] ($ws)" > "$out"; return; fi
  for k in 1 3 10; do
    got=$(NFCAST_RB_SO=$so NFCAST_RB_SO_AFTER=$k NFCAST_RB_PRINT_VALUE=1 "$X" "$work/$base.ir" 2>&1); gs=$?
    if [ "$got" != "$want" ] || [ $gs != $ws ]; then
      echo "FAIL $base: switched after $k calls gave [$got] ($gs), interpreted [$want] ($ws)" > "$out"; return
    fi
  done
  # the object has the on-stack replacement entries of the module the tier compiled (it fell back to the plain one if not)
  k=$("$X" --compiled-ir "$work/$base.ir" | grep -c '^(function "[^"]*__nfcast_osr"')
  if [ "$(nm -D --defined-only "$so" | grep -c '__nfcast_osr$')" != "$k" ]; then
    echo "FAIL $base: the object lacks on-stack replacement entries ($k expected)" > "$out"; return
  fi
  for k in 1 5; do
    got=$(NFCAST_RB_SO=$so NFCAST_RB_OSR_AFTER=$k NFCAST_RB_PRINT_VALUE=1 "$X" "$work/$base.ir" 2>&1); gs=$?
    if [ "$got" != "$want" ] || [ $gs != $ws ]; then
      echo "FAIL $base: switched at loop back-edge $k gave [$got] ($gs), interpreted [$want] ($ws)" > "$out"; return
    fi
  done
  echo OK > "$out"
}

jobs=${NFCAST_RB_JOBS:-$(nproc 2> /dev/null || echo 4)}
case $jobs in '' | *[!0-9]* | 0) jobs=1 ;; esac
# several modules in one runtime (multi.sh, mostly the World host's build): run from here, in one of the $jobs slots of the
# programs below; its output and status are reported at the end, where it was run before
{ LOWER=$work/lower "$root/tests/nfcast-rb/multi.sh" > "$work/multi.out" 2>&1; echo $? > "$work/multi.status"; } &
# precompile: mrbc_rb starts in ~0.2 s under bundle exec and compiles a program in a few ms; bin/mrbc_rb_batch compiles every
# value program in $jobs Ruby processes (MrbcRb::Cli.run in-process, the same RITE bytes). A program it does not compile is
# left to lower, which runs $MRBC on it as before.
if [ -n "$mrbc_batch" ]; then
  eval "fast_ruby=($(ruby "$root/bc2cpp/tools/script_world/reference_ruby.rb"))" || exit 1
  for rb in "$root"/tests/mrbbc/lower/*.rb; do
    base=$(basename "$rb" .rb)
    [ -n "${NFCAST_RB_ONLY:-}" ] && case $base in $NFCAST_RB_ONLY) ;; *) continue ;; esac
    printf '%s\t%s\n' "$rb" "$work/pre/$base.rite"
  done > "$work/mrbc_batch.list"
  mkdir -p "$work/pre"
  batch_pids=()
  for ((i = 0; i < jobs; i++)); do
    awk -v n="$jobs" -v i="$i" 'NR % n == i' "$work/mrbc_batch.list" | "${fast_ruby[@]}" "$mrbc_batch" &
    batch_pids+=($!)
  done
  wait "${batch_pids[@]}"
fi
# $jobs programs at a time (multi.sh holds one slot until it ends): a new one starts as soon as one ends (wait -n), not when
# the slowest of a group of $jobs does
running=1 # multi.sh
for rb in "$root"/tests/mrbbc/lower/*.rb; do
  base=$(basename "$rb" .rb)
  [ -n "${NFCAST_RB_ONLY:-}" ] && case $base in $NFCAST_RB_ONLY) ;; *) continue ;; esac
  if [ "$running" -ge "$jobs" ]; then
    if [ "${BASH_VERSINFO[0]}" -ge 5 ] || { [ "${BASH_VERSINFO[0]}" -eq 4 ] && [ "${BASH_VERSINFO[1]}" -ge 3 ]; }; then
      wait -n
      running=$((running - 1))
    else
      wait # bash before 4.3 has no wait -n
      running=0
    fi
  fi
  check_program "$rb" &
  running=$((running + 1))
done
wait
fail=0
ok=0
for r in "$work"/r_*; do
  [ -e "$r" ] || continue
  if [ "$(cat "$r")" = OK ]; then ok=$((ok + 1)); else cat "$r"; fail=1; fi
done

# on-stack replacement: loops at the top level and in methods, switched to compiled code in the middle of each, with values
# (locals, objects, strings, a hash) computed across the switch, and a raise rescued and an ensure after it
cat > "$work/osr.rb" << 'EOF'
class Acc
  attr_reader :items, :total
  def initialize
    @items = []
    @total = 0
  end

  def add(x)
    @items << x
    @total += x
  end
end

def method_loop(n)
  s = 0
  i = 0
  strs = []
  acc = Acc.new
  while i < n
    s += i * 2
    strs << "v#{i}" if i % 50 == 0
    acc.add(i) if i % 7 == 0
    begin
      raise ArgumentError, "bad #{i}" if i % 97 == 13
    rescue ArgumentError => e
      strs << e.message
    ensure
      s += 1 if i % 97 == 13
    end
    i += 1
  end
  j = n
  until j <= 0
    j -= 3
    s -= 1
  end
  [s, strs.join(","), acc.total, acc.items.size, j]
end

def raises_after(n)
  i = 0
  log = []
  begin
    while true
      i += 1
      log << "s#{i}" if i % 100 == 0
      raise "stop at #{i}" if i == n
    end
  rescue => e
    log << e.message
  ensure
    log << :ensured
  end
  log
end

total = 0
i = 0
h = {}
str = +""
while i < 3000
  total += i
  h[i % 17] = (h[i % 17] || 0) + i
  str << (i % 10).to_s if i % 300 == 0
  i += 1
end
puts [total, h.size, h[3], str].inspect
puts method_loop(1000).inspect
puts raises_after(450).inspect
k = 0
loop do
  k += 1
  break if k == 500
end
puts k
sum = 0
(1..200).map { |x| x * x }.each { |x| sum += x }
puts sum
x = 0
begin
  while x < 1000
    x += 1
    raise IndexError, "top #{x}" if x == 777
  end
rescue IndexError => e
  puts e.message
ensure
  puts [:top_ensure, x].inspect
end
EOF
if lower "$work/osr.rb" osr; then
  want=$(NFCAST_RB_TIER=off "$X" "$work/osr.ir" 2>&1)
  NFCAST_RB_CACHE=$work/cache_osr NFCAST_RB_TIER=sync "$X" "$work/osr.ir" > /dev/null 2>&1
  so=$(ls "$work/cache_osr"/*.so 2> /dev/null)
  case $want in *'[:top_ensure, 777]') ;; *) echo "FAIL osr: interpreted output [$want]"; fail=1 ;; esac
  # back-edges: the top-level loop is 1-3000, method_loop's loops 3001-4334, raises_after's 4335-4783, the last loop 4784-5559
  for k in 1 2 1500 3000 3001 3002 3700 4334 4335 4600 4783 4784 5200 5500; do
    got=$(NFCAST_RB_SO=$so NFCAST_RB_OSR_AFTER=$k NFCAST_RB_STATS=1 "$X" "$work/osr.ir" 2> "$work/osr.err")
    if [ "$got" != "$want" ] || ! grep -q ' [1-9][0-9]* on-stack replacements' "$work/osr.err"; then
      echo "FAIL osr: switched at back-edge $k: [$got], stderr [$(cat "$work/osr.err")], interpreted [$want]"; fail=1
    fi
  done
else
  echo "FAIL osr: lowering"; fail=1
fi
# the background compile of a long top-level loop: the run that compiles it moves to compiled code in the loop (without
# on-stack replacement the whole loop would be interpreted, as mrb_irep_0 is called once)
cat > "$work/top_loop.rb" << 'EOF'
i = 0
s = 0
while i < 20_000_000
  s += i & 7
  i += 1
end
puts s
EOF
lower "$work/top_loop.rb" top_loop || { echo "FAIL osr background: lowering"; fail=1; }
got=$(NFCAST_RB_CACHE=$work/cache_top NFCAST_RB_TIER_AFTER=100 NFCAST_RB_VERBOSE=1 NFCAST_RB_STATS=1 "$X" "$work/top_loop.ir" 2> "$work/top.err")
if [ "$got" != 70000000 ] || ! grep -q '^nfcast-rb: running compiled' "$work/top.err" ||
   ! grep -q ' 1 on-stack replacements' "$work/top.err"; then
  echo "FAIL osr background: output [$got], stderr:"; cat "$work/top.err"; fail=1
fi

# the background compile: fib(33) runs long enough interpreted (about 11 million calls, a second or more) for the compile to
# finish first; fib(30) no longer did on CI once the interpreter got faster (0.3 s here)
cat > "$work/long.rb" << 'EOF'
def fib(n) = n < 2 ? n : fib(n - 1) + fib(n - 2)
puts fib(33)
EOF
lower "$work/long.rb" long || { echo "FAIL background: lowering"; fail=1; }
got=$(NFCAST_RB_CACHE=$work/cache_bg NFCAST_RB_TIER_AFTER=100 NFCAST_RB_VERBOSE=1 NFCAST_RB_STATS=1 "$X" "$work/long.ir" 2> "$work/bg.err")
if [ "$got" != 3524578 ] || ! grep -q '^nfcast-rb: compiling in the background' "$work/bg.err" ||
   ! grep -q '^nfcast-rb: running compiled' "$work/bg.err" || grep -q ' 0 compiled calls' "$work/bg.err"; then
  echo "FAIL background: output [$got], stderr:"; cat "$work/bg.err"; fail=1
fi
[ "$(ls "$work/cache_bg" | grep -c '\.so$')" = 1 ] || { echo "FAIL background: cache entries: $(ls -A "$work/cache_bg")"; fail=1; }
# the next run is compiled from the start; a second program has an entry of its own
NFCAST_RB_CACHE=$work/cache_bg NFCAST_RB_STATS=1 "$X" "$work/long.ir" > /dev/null 2> "$work/bg2.err"
grep -q '^nfcast-rb: 0 interpreted calls' "$work/bg2.err" || { echo "FAIL background: the second run: $(cat "$work/bg2.err")"; fail=1; }
printf 'puts 6 * 7\n' > "$work/other.rb"
lower "$work/other.rb" other && NFCAST_RB_CACHE=$work/cache_bg NFCAST_RB_TIER=sync "$X" "$work/other.ir" > /dev/null
[ "$(ls "$work/cache_bg" | grep -c '\.so$')" = 2 ] || { echo "FAIL cache: two programs, entries: $(ls -A "$work/cache_bg")"; fail=1; }
# no temporary file of a compile is left
[ -z "$(ls -A "$work/cache_bg" | grep -v '\.so$')" ] || { echo "FAIL cache: leftovers: $(ls -A "$work/cache_bg")"; fail=1; }

# a cache directory others can write to is refused: the program runs, interpreted, and nothing is compiled
mkdir -m 0777 "$work/open_cache"
chmod 0777 "$work/open_cache"
got=$(NFCAST_RB_CACHE=$work/open_cache NFCAST_RB_TIER=sync NFCAST_RB_VERBOSE=1 "$X" "$work/other.ir" 2> "$work/open.err")
if [ "$got" != 42 ] || ! grep -q 'unusable; interpreting only' "$work/open.err" || [ -n "$(ls -A "$work/open_cache")" ]; then
  echo "FAIL open cache: output [$got], stderr [$(cat "$work/open.err")], entries [$(ls -A "$work/open_cache")]"; fail=1
fi

# the tier's assembler (x86-64 and arm64 Linux): qbe-as and ld make the object, no cc run; NFCAST_RB_AS=cc, and an assembler that
# refuses the file, use cc. Each gives the interpreter's output.
case "$(uname -sm)" in "Linux x86_64" | "Linux aarch64")
  mkdir -p "$work/shim"
  printf '#!/bin/sh\necho run >> "%s"\nexec %s "$@"\n' "$work/cc.log" "$(command -v cc)" > "$work/shim/cc"
  chmod +x "$work/shim/cc"
  want=$(NFCAST_RB_TIER=off "$X" "$work/osr.ir" 2>&1)
  for as in "" cc /bin/false; do
    rm -rf "$work/cc.log" "$work/cache_as"
    got=$(env -u CC NFCAST_RB_AS="$as" PATH="$work/shim:$PATH" NFCAST_RB_CACHE="$work/cache_as" NFCAST_RB_TIER=sync "$X" "$work/osr.ir" 2>&1)
    [ "$got" = "$want" ] && [ -n "$(ls "$work/cache_as" | grep '\.so$')" ] ||
      { echo "FAIL assembler [$as]: [$got], entries [$(ls -A "$work/cache_as")]"; fail=1; }
    if [ -z "$as" ]; then [ ! -e "$work/cc.log" ]; else [ -e "$work/cc.log" ]; fi ||
      { echo "FAIL assembler [$as]: cc $([ -e "$work/cc.log" ] && echo was || echo was not) run"; fail=1; }
  done
  ;;
esac

# several modules in one runtime, through the mruby API (multi.sh, run above with the programs)
wait
cat "$work/multi.out"
[ "$(cat "$work/multi.status" 2> /dev/null)" = 0 ] || fail=1

if [ $fail -ne 0 ]; then
  echo "nfcast-rb: FAILED"
  exit 1
fi
echo "nfcast-rb: $ok programs agree interpreted, compiled, cached, mixed and switched in their loops; the on-stack replacement, background switch and cache checks pass"
