#!/usr/bin/env bash
# nfcast, the self-specializing AST interpreter in lib/ast, on its own (docs/notes/ast.md): per back end, builds with nfcxx
#   - tests/ast/engine.cpp   checks through the C++ API (specialization counters, the collector, host objects, errors)
#   - tests/ast/tier.cpp     checks of the tier through the C++ API (what is compiled and when, bailouts, the cache, failures)
#   - tests/ast/driver.cpp   runs every tests/ast/cases/*.lua; its stdout must equal the .out file next to it, which a real
#                            Lua 5.4 wrote (tests/ast/regen.sh), in six configurations: with the inlining of small functions as it
#                            is by default, as early as possible (NFCAST_INLINE_WARM=1) and off (NFCAST_INLINE=0); with the tier on
#                            and every function compiled at its first call (NFCAST_TIER=sync, NFCAST_TIER_THRESHOLD=1), with and
#                            without early inlining; and with the tier compiling in the background (NFCAST_TIER=async), where
#                            which calls run as native code depends on timing and the output must not. The collector runs at its
#                            default; its forced-collection stress (NFCAST_GC_STRESS=1) is covered by engine.cpp and tier.cpp, not here
#   - tests/ast/luajit/*.lua  the LuaJIT 2.1/3.0 syntax and libraries (docs/notes/luajit.md), in the same seven configurations; their
#                            .out files are nfcast's, checked by hand against LuaJIT v2.1 where the two languages agree (5.4
#                            integers, error messages and 64-bit operators are not LuaJIT's). NFCAST_EXT=0 must refuse syntax.lua;
#                            luajit/bind/bind.lua runs with NFCAST_BIND=1 (early binding of library fields), plain and with the tier;
#                            luajit/ffi/ffi.lua with NFCAST_FFI=1 (the ffi library), likewise
#   - tests/ast/embed.cpp    an embedding without the native tiers (lib/ast/nfcast_notier.cpp)
#   - tests/ast/lua51/*.lua   Lua 5.1 programs, with NFCAST_LUA51=1; a real Lua 5.1 wrote their .out files (LUA51=/path/to/lua5.1
#                            tests/ast/regen.sh)
#   - tests/ast/counts/loop.lua  the node-evaluation count (State::stats.node_evals, in a -DNFCAST_COUNT_NODES build) of a known program: 28
#   - tests/ast/counts/*.lua  the counts per line of that build (NFCAST_COUNT_LINES, lines.py): lines.lua, bytes.lua, grow.lua, and
#                            sql.lua for the SQL machine (needs SQLite's source: scripts/setup-sqlvm.sh fetches it; skipped without)
#   - tests/ast/counts/guest.cpp, guest_sql.lua (guest.py)  the bytes a host reports (State::report_bytes), and the SQL machine's
#                            keys, built-in functions, deletes and trigger sub-programs
#   NFCXX_BACKEND=pathb|gcc|qbe   (default: pathb and gcc)
#                            cases/inline_loops.lua ends in a deep recursion (pcall of an infinite one) that the engine cuts at
#                            State::max_depth = 1500 levels, a depth it sizes for about 1 KB of C++ stack per level: on Path B it needs
#                            the stack of the frames of the SSA route (docs/notes/pathb-ssa-qbe.md, "Frames"), not gcc's
#   - tests/ast/counts/jitbytes.lua  the bytes per line of the JIT's counters and of the count build, exact; no tier takes work
#                            over in either count run
#   - tests/ast/counts/merged.lua, jitbytes.lua  a merged count run (NFCAST_COUNT_LINES and NFCAST_JIT_COUNT, merged.py): the line
#                            file's bytes are those of a run with no tier, and its Mi the JIT file's instructions
#   - tests/ast/counts/tier.lua  a count run the C tier takes part in (NFCAST_COUNT_LINES and NFCAST_TIER_COUNT=1, tier.py): the exact
#                            bytes of every line, with no tier, with the C tier and with the JIT as well; guest.cpp likewise
#   - tests/ast/tier_jit.sh  the tier's pathb-jit route (NFCAST_TIER_JIT=pathb: a unit's IL compiled in the host process), with the
#                            Path B build of the driver; skipped without build/pathb-jit/libpathb-jit.so. With NFCAST_TIER_JIT=pathb in the
#                            environment this whole script runs its tier configurations on that route
#   - tests/ast/tier_il.sh   the tier's IL route (NFCAST_TIER_JIT=il: the tier writes a unit's IL itself and pathb-jit compiles it in the
#                            host process, with no child process), likewise; NFCAST_TIER_JIT=il runs this whole script on it
#   - tests/ast/jit.cpp      the machine-code tier for loops (docs/notes/ast.md, "JIT") against the interpreter, with its counters;
#                            the driver cases also run once with the tier on and --jit (the seventh configuration)
#   - tests/ast/profile/jit_hot.lua  the driver's --jit-profile report (the sampling profiler of the loops, nfcast_jitprof.hpp) names
#                            its hot loop
#   - tests/ast/profile/jit_count.lua  the counters of the JIT's loops (NFCAST_JIT_COUNT): a callgrind file, whose counts agree with
#                            callgrind's instruction by instruction when valgrind is installed (tests/ast/jitcount_check.py)
#                            and the tier-up of the JIT's loops to the C tier (NFCAST_JIT_TIERUP=100, without a C tier, and 0)
#   NFCAST_TIER_CACHE=dir   where the tier keeps the code it compiles (default: the library's, under $TMPDIR; a rerun reuses it)
#   LUA   a Lua 5.4.9 interpreter (optional). When set, the programs of tests/ast/cases and tests/ast/bytecode/cases are dumped with
#         string.dump and each dump is run (plain, with forced collection, and with the tier at threshold 1); the dump must print what
#         the .out next to the source says. tests/ast/bytecode/stack.lua checks the stack functions of a bytecode frame, and
#         refuse.lua (a to-be-closed variable) must be refused at load time (docs/notes/ast.md, "Bytecode"). Without LUA this is skipped
cd "$(dirname "$0")/../.."
. tests/ast/jobs.sh
backends=${NFCXX_BACKEND:-"pathb gcc"}
srcs=(lib/ast/nfcast_core.cpp lib/ast/nfcast_ops.cpp lib/ast/nfcast_parse.cpp lib/ast/nfcast_nodes.cpp lib/ast/nfcast_lib.cpp lib/ast/nfcast_tier.cpp lib/ast/nfcast_jit.cpp lib/ast/nfcast_jitprof.cpp lib/ast/nfcast_bytecode.cpp tools/lua54bc/lua54_chunk.cpp)
unset NFCAST_LUA51 NFCAST_TIER NFCAST_TIER_COUNT NFCAST_TIER_THRESHOLD NFCAST_TIER_DEBUG NFCAST_GC_STRESS NFCAST_INLINE NFCAST_INLINE_WARM NFCAST_EXT NFCAST_BIND NFCAST_FFI
export NFCXX="$PWD/nfcxx"   # the tier finds the driver itself, but the cases run from another directory
fail=0; tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
for be in $backends; do
  jobs=$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)
  out=$tmp/$be; mkdir -p "$out"; objs=(); bad=0
  for f in "${srcs[@]}" tests/ast/driver.cpp tests/ast/engine.cpp tests/ast/tier.cpp tests/ast/jit.cpp tests/ast/embed.cpp lib/ast/nfcast_notier.cpp; do   # compile in parallel
    o=$out/$(basename "$f" .cpp).o; objs+=("$o")
    while [ "$(jobs -rp | wc -l)" -ge "$jobs" ]; do sleep 0.05; done
    job "$o" env NFCXX_BACKEND=$be NFCXX_BORROWCK=warn ./nfcxx -c -O2 -I lib/ast "$f" -o "$o"
  done
  jobs_ok "${objs[@]}" || bad=1
  cat "$out"/*.log | grep -E 'warning: borrow check:$|^[^ "]+: [a-z-]+: .* at .*:[0-9]+$'   # (Path B: -fborrowck=warn; it fails no build)
  if [ $bad = 1 ]; then echo "FAIL $be ast (build)"; cat "$out"/*.log | grep -v prelinker | head -40; fail=1; continue; fi
  eng=(); drv=(); tie=(); jt=(); emb=()
  for o in "${objs[@]}"; do
    case $(basename "$o") in driver.o) drv+=("$o") ;; engine.o) eng+=("$o") ;; tier.o) tie+=("$o") ;; jit.o) jt+=("$o") ;; embed.o|nfcast_notier.o) emb+=("$o") ;; *) eng+=("$o"); drv+=("$o"); tie+=("$o"); jt+=("$o")
        case $(basename "$o") in nfcast_tier.o|nfcast_jit.o|nfcast_jitprof.o) ;; *) emb+=("$o") ;; esac ;; esac
  done
  : > "$out/link.log"
  if ! NFCXX_BACKEND=$be ./nfcxx "${eng[@]}" -o "$out/engine" >> "$out/link.log" 2>&1 ||
     ! NFCXX_BACKEND=$be ./nfcxx "${tie[@]}" -o "$out/tier" >> "$out/link.log" 2>&1 ||
     ! NFCXX_BACKEND=$be ./nfcxx "${jt[@]}" -o "$out/jit" >> "$out/link.log" 2>&1 ||
     ! NFCXX_BACKEND=$be ./nfcxx "${emb[@]}" -o "$out/embed" >> "$out/link.log" 2>&1 ||
     ! NFCXX_BACKEND=$be ./nfcxx "${drv[@]}" -o "$out/driver" >> "$out/link.log" 2>&1; then
    echo "FAIL $be ast (link)"; head -20 "$out/link.log"; fail=1; continue
  fi
  jobs=$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)
  NFCAST_TIER_CACHE="$out/tcache/engine" "$out/engine" > "$out/engine.log" 2>&1 & p_eng=$!
  NFCAST_TIER_CACHE="$out/tcache/tier" NFCXX_BACKEND=$be "$out/tier" > "$out/tier.log" 2>&1 & p_tie=$!
  NFCAST_TIER_CACHE="$out/tcache/jit" NFCXX_BACKEND=$be "$out/jit" > "$out/jit.log" 2>&1 & p_jit=$!
  "$out/embed" > "$out/embed.log" 2>&1 || { echo "FAIL $be ast embed"; head -30 "$out/embed.log"; fail=1; }
  wait "$p_eng" || { echo "FAIL $be ast engine"; head -30 "$out/engine.log"; fail=1; continue; }
  wait "$p_tie" || { echo "FAIL $be ast tier"; head -30 "$out/tier.log"; fail=1; continue; }
  wait "$p_jit" || { echo "FAIL $be ast jit"; head -40 "$out/jit.log"; fail=1; continue; }
  res=$(cat "$out/engine.log")
  tres=$(cat "$out/tier.log")
  jres=$(cat "$out/jit.log")
  n=0
  for lua in tests/ast/cases/*.lua tests/ast/luajit/*.lua; do
    name=$(basename "$lua" .lua); dir=$(dirname "$lua")
    for cfg in "0 NFCAST_INLINE=1 plain" "0 NFCAST_INLINE_WARM=1 inline-early" "0 NFCAST_INLINE=0 no-inline" \
               "sync NFCAST_INLINE=1 tier" "sync NFCAST_INLINE_WARM=1 tier+inline-early" \
               "async NFCAST_INLINE=1 tier-async" "sync NFCAST_INLINE=1 tier+jit --jit"; do
      set -- $cfg; tier=$1; inl=$2; label=$3; jit=${4:-}
      tag=$name.$label
      while [ "$(jobs -rp | wc -l)" -ge "$jobs" ]; do sleep 0.02; done
      (
        # the .fail file is there until the case has passed, so a case that is killed counts as failed
        echo "$be|$dir|$name|$label|$tag" > "$out/$tag.fail"
        mkdir -p "$out/tcache/$tag"
        if (cd "$dir" && env "$inl" NFCXX_BACKEND=$be NFCAST_TIER=$tier NFCAST_TIER_THRESHOLD=1 NFCAST_TIER_CACHE="$out/tcache/$tag" "$out/driver" $jit "$name.lua" > "$out/$tag.out" 2> "$out/$tag.err") &&
           cmp -s "$out/$tag.out" "$dir/$name.out"; then
          rm "$out/$tag.fail"
        fi
      ) &
    done
    n=$((n + 1))
  done
  wait
  for ffail in "$out"/*.fail; do
    [ -e "$ffail" ] || continue
    IFS='|' read -r fbe fdir fname flabel ftag < "$ffail"
    echo "FAIL $fbe ast case $fdir/$fname ($flabel)"; diff "$fdir/$fname.out" "$out/$ftag.out" | head -10; head -5 "$out/$ftag.err"; fail=1
  done
  # The LuaJIT syntax extensions (docs/notes/luajit.md) are on by default; NFCAST_EXT=0 is the strict Lua 5.4 parser, which refuses them.
  if (cd tests/ast/luajit && NFCAST_EXT=0 NFCXX_BACKEND=$be "$out/driver" syntax.lua > "$out/strict.out" 2>&1) ||
     ! grep -q "^lua: syntax.lua:3: " "$out/strict.out"; then
    echo "FAIL $be ast strict: NFCAST_EXT=0 did not refuse tests/ast/luajit/syntax.lua"; head -3 "$out/strict.out"; fail=1
  fi
  # State::bind_globals (NFCAST_BIND=1): tests/ast/luajit/bind/bind.lua, interpreted and with the tier at threshold 1 (its kernels
  # call the bound math.sqrt and math.abs).
  for cfg in "0 plain" "sync tier"; do
    set -- $cfg
    if ! (cd tests/ast/luajit/bind && env NFCAST_BIND=1 NFCXX_BACKEND=$be NFCAST_TIER=$1 NFCAST_TIER_THRESHOLD=1 NFCAST_TIER_CACHE="$out/tcache/bind.$2" "$out/driver" bind.lua > "$out/bind.$2.out" 2> "$out/bind.$2.err") ||
       ! cmp -s "$out/bind.$2.out" tests/ast/luajit/bind/bind.out; then
      echo "FAIL $be ast case luajit/bind/bind ($2, NFCAST_BIND=1)"; diff tests/ast/luajit/bind/bind.out "$out/bind.$2.out" | head -10; head -5 "$out/bind.$2.err"; fail=1
    fi
  done
  # Lua 5.1 programs (NFCAST_LUA51=1): tests/ast/lua51/*.lua, whose .out files a real Lua 5.1 wrote.
  for lua in tests/ast/lua51/*.lua; do
    name=$(basename "$lua" .lua)
    for cfg in "0 plain" "sync tier" "sync tier+jit --jit"; do
      set -- $cfg
      if ! (cd tests/ast/lua51 && env NFCAST_LUA51=1 NFCXX_BACKEND=$be NFCAST_TIER=$1 NFCAST_TIER_THRESHOLD=1 NFCAST_TIER_CACHE="$out/tcache/lua51.$name.$2" "$out/driver" ${3:-} "$name.lua" > "$out/lua51.$name.$2.out" 2> "$out/lua51.$name.$2.err") ||
         ! cmp -s "$out/lua51.$name.$2.out" "tests/ast/lua51/$name.out"; then
        echo "FAIL $be ast case lua51/$name ($2, NFCAST_LUA51=1)"; diff "tests/ast/lua51/$name.out" "$out/lua51.$name.$2.out" | head -10; head -5 "$out/lua51.$name.$2.err"; fail=1
      fi
    done
  done
  # The ffi library (NFCAST_FFI=1): tests/ast/luajit/ffi/ffi.lua calls the C library and libm, interpreted and with the tier.
  for cfg in "0 plain" "sync tier"; do
    set -- $cfg
    if ! (cd tests/ast/luajit/ffi && env NFCAST_FFI=1 NFCXX_BACKEND=$be NFCAST_TIER=$1 NFCAST_TIER_THRESHOLD=1 NFCAST_TIER_CACHE="$out/tcache/ffi.$2" "$out/driver" ffi.lua > "$out/ffi.$2.out" 2> "$out/ffi.$2.err") ||
       ! cmp -s "$out/ffi.$2.out" tests/ast/luajit/ffi/ffi.out; then
      echo "FAIL $be ast case luajit/ffi/ffi ($2, NFCAST_FFI=1)"; diff tests/ast/luajit/ffi/ffi.out "$out/ffi.$2.out" | head -10; head -5 "$out/ffi.$2.err"; fail=1
    fi
  done
  echo "ok   $be ast: $(tail -1 <<<"$res"); $n programs equal to Lua 5.4 or to the LuaJIT-syntax .out files of tests/ast/luajit (with inlining on, early and off, with the tier at threshold 1 (also with early inlining), and with it compiling in the background)"
  echo "ok   $be ast tier: $(tail -1 <<<"$tres")"
  echo "ok   $be ast jit: $(tail -1 <<<"$jres")"
  # The tier's pathb-jit route (docs/notes/ast.md, "In process through pathb-jit"; tests/ast/tier_jit.sh) with this build of the driver:
  # the IL of each unit compiled in the host by build/pathb-jit/libpathb-jit.so. It reports a skip where that library is not built.
  if [ "$be" = pathb ]; then tests/ast/tier_jit.sh "$out/driver" || fail=1; fi
  # The tier's IL route ("The IL written by the tier"; tests/ast/tier_il.sh): no child process at all. Skipped likewise.
  if [ "$be" = pathb ]; then tests/ast/tier_il.sh "$out/driver" || fail=1; fi
  # The profile of the tier (docs/notes/profiler.md, "Next steps", item 4): with NFCAST_TIER_PROFILE=1 the compiled functions call the
  # profiler runtime, and NFCXX_PROFILE gets their enters and exits (tests/prof/check_any.c checks them). Each case compiles one shared
  # object, which carries the runtime, so each writes the profile itself. Without the switch no profile is written.
  gcc -std=c11 -O2 -Wall -Wextra -Werror tests/prof/check_any.c -o "$out/check_any" || { echo "FAIL $be ast profile (check_any)"; fail=1; }
  prof_ok=1
  rm -f "$out/fib.prof"
  if ! (cd tests/ast/profile && env NFCXX_BACKEND=$be NFCAST_TIER=sync NFCAST_TIER_THRESHOLD=1 NFCAST_TIER_PROFILE=1 NFCXX_PROFILE="$out/fib.prof" "$out/driver" fib.lua > "$out/fib.out" 2> "$out/fib.err") ||
     ! grep -qx "6765" "$out/fib.out" || ! "$out/check_any" "$out/fib.prof" | grep -q "sites=1 pairs=21891 threads=1"; then
    echo "FAIL $be ast profile fib"; head -5 "$out/fib.err"; "$out/check_any" "$out/fib.prof" 2>&1 | head -3; prof_ok=0; fail=1
  fi
  rm -f "$out/abort.prof"
  if ! (cd tests/ast/profile && env NFCXX_BACKEND=$be NFCAST_TIER=sync NFCAST_TIER_THRESHOLD=1 NFCAST_TIER_PROFILE=1 NFCXX_PROFILE="$out/abort.prof" "$out/driver" abort.lua > "$out/abort.out" 2> "$out/abort.err") ||
     ! grep -q "attempt to divide by zero" "$out/abort.out" || ! "$out/check_any" "$out/abort.prof" | grep -q "sites=1 pairs=1 threads=1"; then
    echo "FAIL $be ast profile abort"; cat "$out/abort.out"; head -5 "$out/abort.err"; "$out/check_any" "$out/abort.prof" 2>&1 | head -3; prof_ok=0; fail=1
  fi
  # Two compiled units in one run: each has its own shared object, and the profile must hold the records of both (one runtime
  # for the process, docs/notes/profiler.md, "Next steps", item 4). tri makes 11 calls, fib(20) makes 21891.
  rm -f "$out/two.prof"
  if ! (cd tests/ast/profile && env NFCXX_BACKEND=$be NFCAST_TIER=sync NFCAST_TIER_THRESHOLD=1 NFCAST_TIER_PROFILE=1 NFCXX_PROFILE="$out/two.prof" "$out/driver" two.lua > "$out/two.out" 2> "$out/two.err") ||
     ! grep -qx "55" "$out/two.out" || ! grep -qx "6765" "$out/two.out" || ! "$out/check_any" "$out/two.prof" | grep -q "sites=2 pairs=21902 threads=1" ||
     ! grep -qa "nfcast_tier:two.lua:3:local 'tri'" "$out/two.prof" || ! grep -qa "nfcast_tier:two.lua:4:local 'fib'" "$out/two.prof"; then
    echo "FAIL $be ast profile two units"; cat "$out/two.out"; head -5 "$out/two.err"; "$out/check_any" "$out/two.prof" 2>&1 | head -3; prof_ok=0; fail=1
  fi
  # The JIT's loops (docs/notes/profiler.md, "nfcast JIT"): the host calls the runtime around each run of a loop's machine code, and
  # names the loop's site; how many runs there are depends on when each loop is taken over, so the check is the names and the pairing.
  rm -f "$out/jit.prof"
  if ! (cd tests/ast/profile && env NFCXX_BACKEND=$be NFCAST_TIER=sync NFCAST_TIER_PROFILE=1 NFCXX_PROFILE="$out/jit.prof" "$out/driver" --jit jit.lua > "$out/jit.out" 2> "$out/jit.err") ||
     ! grep -q "^25000250000" "$out/jit.out" || ! "$out/check_any" "$out/jit.prof" > /dev/null ||
     ! grep -qa "nfcast_jit:jit.lua:7:for" "$out/jit.prof" || ! grep -qa "nfcast_jit:jit.lua:11:while" "$out/jit.prof"; then
    echo "FAIL $be ast profile jit"; cat "$out/jit.out"; head -5 "$out/jit.err"; "$out/check_any" "$out/jit.prof" 2>&1 | head -3; prof_ok=0; fail=1
  fi
  rm -f "$out/plain.prof"
  (cd tests/ast/profile && env NFCXX_BACKEND=$be NFCAST_TIER=sync NFCAST_TIER_THRESHOLD=1 NFCXX_PROFILE="$out/plain.prof" "$out/driver" fib.lua > "$out/plain.out") && grep -qx "6765" "$out/plain.out" && test ! -e "$out/plain.prof" ||
    { echo "FAIL $be ast profile: a profile written without NFCAST_TIER_PROFILE"; fail=1; prof_ok=0; }
  [ $prof_ok = 1 ] && echo "ok   $be ast profile: the compiled fib writes 21891 enter/exit pairs, an abandoned run closes its call, two compiled units share one profile with their functions named, the JIT's loops are named sites, and no profile without NFCAST_TIER_PROFILE"
  # The sampling profiler of the JIT's loops (docs/notes/ast.md, "JIT profile"; x86-64 Linux only): --jit-profile writes the report to
  # NFCAST_JIT_PROFILE_OUT, and it names the hot loop of jit_hot.lua by its line. The samples are not counted here (tests/ast/jit.cpp
  # checks that they land in the loop); the program's output must not change.
  if [ "$(uname -s)-$(uname -m)" = Linux-x86_64 ]; then
    rm -f "$out/jitprof.txt"
    if (cd tests/ast/profile && env NFCXX_BACKEND=$be NFCAST_TIER=sync NFCAST_JIT_PROFILE_OUT="$out/jitprof.txt" "$out/driver" --jit-profile jit_hot.lua > "$out/jitprof.out" 2> "$out/jitprof.err") &&
       grep -qx "59800167166833333" "$out/jitprof.out" && grep -q "^nfcast JIT profile: " "$out/jitprof.txt" && grep -q "for loop at jit_hot.lua:4 in main chunk" "$out/jitprof.txt"; then
      echo "ok   $be ast jit profile: --jit-profile reports the hot loop of jit_hot.lua ($(head -1 "$out/jitprof.txt" | sed 's/^nfcast JIT profile: //'))"
    else
      echo "FAIL $be ast jit profile"; cat "$out/jitprof.out"; head -5 "$out/jitprof.err"; head -8 "$out/jitprof.txt" 2>/dev/null; fail=1
    fi
    # perf (docs/notes/ast.md, "JIT", "perf"): NFCAST_JIT_PERF=dump writes a jitdump whose code load of the loop is preceded by its
    # debug info, the Lua lines 4 to 6 (tests/ast/jitdump_check.c checks the layout too); NFCAST_JIT_PERF=map lists the loop.
    gcc -std=c11 -O2 -Wall -Wextra -Werror tests/ast/jitdump_check.c -o "$out/jitdump_check" || { echo "FAIL $be ast jit perf (jitdump_check)"; fail=1; }
    rm -rf "$out/perfdir"; mkdir -p "$out/perfdir"
    if (cd tests/ast/profile && env NFCXX_BACKEND=$be NFCAST_TIER=sync NFCAST_JIT_PERF=dump NFCAST_JIT_PERF_DIR="$out/perfdir" "$out/driver" --jit jit_hot.lua > "$out/perfdump.out" 2>&1) &&
       grep -qx "59800167166833333" "$out/perfdump.out" &&
       "$out/jitdump_check" "$out"/perfdir/jit-*.dump nfcast_jit:jit_hot.lua:4:for 4 5 6 > "$out/perfdump.check" 2>&1 &&
       pid=$(cd tests/ast/profile && env NFCXX_BACKEND=$be NFCAST_TIER=sync NFCAST_JIT_PERF=map sh -c 'echo $$; exec "$0" --jit jit_hot.lua' "$out/driver" | head -1) &&
       grep -q " nfcast_jit:jit_hot.lua:4:for$" "/tmp/perf-$pid.map"; then
      echo "ok   $be ast jit perf: the jitdump carries the loop's code and its Lua lines, the perf map names the loop"
    else
      echo "FAIL $be ast jit perf"; cat "$out/perfdump.out" "$out/perfdump.check" 2>/dev/null | head -8; fail=1
    fi
    rm -f "/tmp/perf-${pid:-none}.map"
    # The counters of the JIT's loops (docs/notes/ast.md, "JIT counts"): tests/ast/jit.cpp once more with every loop counted (its
    # results, and the objdump check of the instruction starts, over the code with its counters), and jit_count.lua through the driver:
    # the same output, a callgrind file with its four loops, and with valgrind on the PATH the count of every instruction of every loop
    # equal to callgrind's (tests/ast/jitcount_check.py).
    jc_ok=1
    NFCAST_TIER_CACHE="$out/tcache/jit" NFCXX_BACKEND=$be NFCAST_JIT_COUNT="$out/jitall.cg" "$out/jit" > "$out/jitcount.log" 2>&1 ||
      { echo "FAIL $be ast jit counts: tests/ast/jit.cpp with every loop counted"; tail -20 "$out/jitcount.log"; jc_ok=0; fail=1; }
    rm -f "$out"/jitcount.cg*
    if (cd tests/ast/profile && env NFCXX_BACKEND=$be NFCAST_TIER=sync NFCAST_TIER_THRESHOLD=1 "$out/driver" --jit jit_count.lua > "$out/jitcount0.out" &&
        env NFCXX_BACKEND=$be NFCAST_TIER=sync NFCAST_TIER_THRESHOLD=1 NFCAST_JIT_COUNT="$out/jitcount.%p.cg" "$out/driver" --jit jit_count.lua > "$out/jitcount.out") &&
       cmp -s "$out/jitcount0.out" "$out/jitcount.out" && f=$(ls "$out"/jitcount.[0-9]*.cg) &&
       for l in 5:for 9:for 15:while 21:repeat; do grep -qx "fn=nfcast_jit:jit_count.lua:$l" "$f" || exit 1; done &&
       grep -qx "cfn=nfcast::jit::jit_pow" "$f"; then :; else
      echo "FAIL $be ast jit counts: jit_count.lua"; cat "$out/jitcount.out"; head -20 "$out"/jitcount.*.cg 2>/dev/null; jc_ok=0; fail=1
    fi
    vg_note="no valgrind: not set against callgrind"
    if [ $jc_ok = 1 ] && command -v valgrind > /dev/null 2>&1; then
      if (cd tests/ast/profile && env NFCXX_BACKEND=$be NFCAST_TIER=sync NFCAST_TIER_THRESHOLD=1 NFCAST_JIT_COUNT="$out/jitcount_i.cg" NFCAST_JIT_COUNT_INSTR=1 \
            valgrind --tool=callgrind --dump-instr=yes --compress-pos=no --compress-strings=no --callgrind-out-file="$out/jitcount.vg" \
            "$out/driver" --jit jit_count.lua > /dev/null 2>&1) &&
         python3 tests/ast/jitcount_check.py "$out/jitcount_i.cg" "$out/jitcount.vg" > "$out/jitcount.cmp"; then
        vg_note="every instruction's count is callgrind's ($(grep -c '^ok' "$out/jitcount.cmp") loops)"
      else
        echo "FAIL $be ast jit counts against callgrind"; cat "$out/jitcount.cmp" 2>/dev/null; jc_ok=0; fail=1
      fi
    fi
    [ $jc_ok = 1 ] && echo "ok   $be ast jit counts: tests/ast/jit.cpp passes with every loop counted; jit_count.lua's loops in a callgrind file; $vg_note"
    # The tier-up (docs/notes/ast.md, "JIT tier-up"): with NFCAST_JIT_TIERUP=100 the machine code of jit_count.lua's loops leaves after
    # 100 iterations, and the C tier takes the three it compiles over (the inner for runs 3 iterations per entry, under the
    # threshold); the output is the same. With a C tier that cannot compile (no driver), each loop leaves once and then stays in
    # machine code; with NFCAST_JIT_TIERUP=0 none leaves.
    tu_ok=1; rm -rf "$out/tcache/tierup-none"
    tu() { (cd tests/ast/profile && env NFCXX_BACKEND=$be NFCAST_TIER=sync NFCAST_TIER_THRESHOLD=1 NFCAST_TIER_CACHE="$out/tcache/tierup" "$@" "$out/driver" --stats --jit jit_count.lua > "$out/tierup.out" 2> "$out/tierup.err") &&
           cmp -s "$out/jitcount0.out" "$out/tierup.out"; }
    tu NFCAST_JIT_TIERUP=100 && grep -q "jit_tierups=3$" "$out/tierup.err" && grep -q "^tier-osr: runs=3 " "$out/tierup.err" ||
      { echo "FAIL $be ast jit tier-up"; cat "$out/tierup.out" "$out/tierup.err"; tu_ok=0; fail=1; }
    tu NFCAST_JIT_TIERUP=100 NFCXX=/nonexistent/nfcxx NFCAST_TIER_CACHE="$out/tcache/tierup-none" && grep -q "jit_tierups=3$" "$out/tierup.err" && grep -q "^tier-osr: runs=0 " "$out/tierup.err" ||
      { echo "FAIL $be ast jit tier-up without a C tier"; cat "$out/tierup.out" "$out/tierup.err"; tu_ok=0; fail=1; }
    tu NFCAST_JIT_TIERUP=0 && grep -q "jit_tierups=0$" "$out/tierup.err" && grep -q "^tier-osr: runs=0 " "$out/tierup.err" ||
      { echo "FAIL $be ast jit tier-up off"; cat "$out/tierup.out" "$out/tierup.err"; tu_ok=0; fail=1; }
    # A count run keeps the C tier out: no tier-up, and the file is the one a run without the tier-up writes.
    for t in 0 100; do
      tu NFCAST_JIT_TIERUP=$t NFCAST_JIT_COUNT="$out/tierup.$t.cg" && grep -q "jit_tierups=0$" "$out/tierup.err" &&
        grep -q "^tier-osr: runs=0 " "$out/tierup.err" && grep -q " compiles=0 " "$out/tierup.err" ||
        { echo "FAIL $be ast jit counts with the tier-up at $t"; cat "$out/tierup.out" "$out/tierup.err"; tu_ok=0; fail=1; }
    done
    cmp -s <(grep -v '^pid:' "$out/tierup.0.cg") <(grep -v '^pid:' "$out/tierup.100.cg") ||
      { echo "FAIL $be ast jit counts: the tier-up changed the counts"; tu_ok=0; fail=1; }
    [ $tu_ok = 1 ] && echo "ok   $be ast jit tier-up: jit_count.lua's loops leave machine code for the C tier at 100 iterations, stay in it when the C tier fails, and never leave with NFCAST_JIT_TIERUP=0 or in a count run"
    # With the profile on too (NFCAST_TIER_PROFILE, NFCXX_PROFILE), the samples go into the profile file as the 0xFFFFFFFB chunk
    # (docs/notes/profile-format.md, "JIT instruction samples"), which only it names the loop in by its long name.
    rm -f "$out/jitprof.prof"
    if (cd tests/ast/profile && env NFCXX_BACKEND=$be NFCAST_TIER=sync NFCAST_TIER_PROFILE=1 NFCXX_PROFILE="$out/jitprof.prof" NFCAST_JIT_PROFILE_OUT="$out/jitprof2.txt" "$out/driver" --jit-profile jit_hot.lua > "$out/jitprof2.out" 2> "$out/jitprof2.err") &&
       grep -qx "59800167166833333" "$out/jitprof2.out" && "$out/check_any" "$out/jitprof.prof" > /dev/null &&
       grep -qa "for loop at jit_hot.lua:4 in main chunk" "$out/jitprof.prof" && grep -qa "nfcast_jit:jit_hot.lua:4:for" "$out/jitprof.prof"; then
      echo "ok   $be ast jit profile in the profile file: the samples chunk and the loop's site"
    else
      echo "FAIL $be ast jit profile in the profile file"; cat "$out/jitprof2.out"; head -5 "$out/jitprof2.err"; "$out/check_any" "$out/jitprof.prof" 2>&1 | head -3; fail=1
    fi
  fi
  # The compute count (docs/notes/profiler.md, "Next steps", item 3): State::stats.node_evals counts the interpreter's node evaluations
  # only in a build with -DNFCAST_COUNT_NODES (the default build compiles the counter out, so its count is 0). This block builds the
  # whole engine and the driver once more with that define, into $out/count, and runs tests/ast/counts/loop.lua there: it makes exactly
  # 28 evaluations (its comment works them out, by phase of the arithmetic node). The default driver must report 0.
  cdir=$out/count; mkdir -p "$cdir"; cobjs=(); cbad=0
  for f in "${srcs[@]}" tests/ast/driver.cpp; do
    o=$cdir/$(basename "$f" .cpp).o; cobjs+=("$o")
    while [ "$(jobs -rp | wc -l)" -ge "$jobs" ]; do sleep 0.05; done
    job "$o" env NFCXX_BACKEND=$be ./nfcxx -c -O2 -DNFCAST_COUNT_NODES -I lib/ast "$f" -o "$o"
  done
  jobs_ok "${cobjs[@]}" || cbad=1
  cnt_ok=1
  if [ $cbad = 1 ] || ! NFCXX_BACKEND=$be ./nfcxx "${cobjs[@]}" -o "$cdir/driver" > "$cdir/link.log" 2>&1; then
    echo "FAIL $be ast node counts (count build)"; head -10 "$cdir"/*.log | grep -v prelinker; cnt_ok=0; fail=1
  elif ! (cd tests/ast/counts && NFCXX_BACKEND=$be "$cdir/driver" --stats loop.lua > "$out/counts.out" 2> "$out/counts.err") ||
     [ "$(cat "$out/counts.out")" != 15 ] || ! grep -q " node_evals=28$" "$out/counts.err"; then
    echo "FAIL $be ast node counts: count build, loop.lua (expected 15 and node_evals=28)"; cat "$out/counts.out"; tail -1 "$out/counts.err"; cnt_ok=0; fail=1
  fi
  if ! (cd tests/ast/counts && NFCXX_BACKEND=$be "$out/driver" --stats loop.lua > "$out/counts0.out" 2> "$out/counts0.err") ||
     ! grep -q " node_evals=0$" "$out/counts0.err"; then
    echo "FAIL $be ast node counts: the default build counted"; tail -1 "$out/counts0.err"; cnt_ok=0; fail=1
  fi
  # Counts per line (docs/notes/ast.md, "Counts per line"): NFCAST_COUNT_LINES in the count build, from both interpreters.
  if [ -x "$cdir/driver" ]; then
    if (cd tests/ast/counts && NFCAST_COUNT_LINES="$cdir/lines.cg" NFCXX_BACKEND=$be "$cdir/driver" --stats lines.lua > "$out/lines.out" 2> "$out/lines.err") &&
       python3 -I tests/ast/counts/lines.py ast "$cdir/lines.cg" "$(sed -n 's/.* node_evals=//p' "$out/lines.err")"; then
      echo "ok   $be ast line counts: the lines of tests/ast/counts/lines.lua add up to node_evals"
    else
      echo "FAIL $be ast line counts"; cat "$out/lines.err"; fail=1
    fi
    if (cd tests/ast/counts && NFCAST_COUNT_LINES="$cdir/bytes.cg" NFCXX_BACKEND=$be "$cdir/driver" bytes.lua > "$out/bytes.out") &&
       python3 -I tests/ast/counts/lines.py bytes "$cdir/bytes.cg"; then
      echo "ok   $be ast byte counts: the bytes each line of tests/ast/counts/bytes.lua reads and writes, built-ins included"
    else
      echo "FAIL $be ast byte counts"; fail=1
    fi
    if (cd tests/ast/counts && NFCAST_FFI=1 NFCAST_COUNT_LINES="$cdir/grow.cg" NFCXX_BACKEND=$be "$cdir/driver" grow.lua > "$out/grow.out") &&
       python3 -I tests/ast/counts/lines.py grow "$cdir/grow.cg"; then
      echo "ok   $be ast growth counts: the bytes of table growth, next's scan, pattern re-reads and ffi strings (tests/ast/counts/grow.lua)"
    else
      echo "FAIL $be ast growth counts"; fail=1
    fi
    if (cd tests/ast/counts && NFCAST_COUNT_LINES="$cdir/stores.cg" NFCXX_BACKEND=$be "$cdir/driver" stores.lua > "$out/stores.out") &&
       python3 -I tests/ast/counts/stores.py "$cdir/stores.cg"; then
      echo "ok   $be ast store counts: the bytes stored to globals and by assignments with several targets (tests/ast/counts/stores.lua)"
    else
      echo "FAIL $be ast store counts"; fail=1
    fi
    if [ -n "${LUA:-}" ] && "$LUA" -v 2>&1 | grep -q '^Lua 5\.4\.9\b'; then
      if (cd tests/ast/counts && "$LUA" ../../lua54bc/dump.lua lines.lua "$cdir/lines.luac" full) &&
         NFCAST_COUNT_LINES="$cdir/lines.bc.cg" NFCXX_BACKEND=$be "$cdir/driver" "$cdir/lines.luac" > "$out/lines.bc.out" &&
         cmp -s "$out/lines.out" "$out/lines.bc.out" && python3 -I tests/ast/counts/lines.py bytecode "$cdir/lines.bc.cg"; then
        echo "ok   $be ast bytecode line counts: the instructions of each line of tests/ast/counts/lines.lua"
      else
        echo "FAIL $be ast bytecode line counts"; fail=1
      fi
      if (cd tests/ast/counts && "$LUA" ../../lua54bc/dump.lua bytes.lua "$cdir/bytes.luac" full) &&
         NFCAST_COUNT_LINES="$cdir/bytes.bc.cg" NFCXX_BACKEND=$be "$cdir/driver" "$cdir/bytes.luac" > "$out/bytes.bc.out" &&
         cmp -s "$out/bytes.out" "$out/bytes.bc.out" && python3 -I tests/ast/counts/lines.py bytes "$cdir/bytes.bc.cg"; then
        echo "ok   $be ast bytecode byte counts: the same bytes per line as the AST interpreter's"
      else
        echo "FAIL $be ast bytecode byte counts"; fail=1
      fi
      if (cd tests/ast/counts && "$LUA" ../../lua54bc/dump.lua grow.lua "$cdir/grow.luac" full) &&
         NFCAST_FFI=1 NFCAST_COUNT_LINES="$cdir/grow.bc.cg" NFCXX_BACKEND=$be "$cdir/driver" "$cdir/grow.luac" > "$out/grow.bc.out" &&
         cmp -s "$out/grow.out" "$out/grow.bc.out" && python3 -I tests/ast/counts/lines.py grow "$cdir/grow.bc.cg"; then
        echo "ok   $be ast bytecode growth counts: the same bytes per line as the AST interpreter's"
      else
        echo "FAIL $be ast bytecode growth counts"; fail=1
      fi
      if (cd tests/ast/counts && "$LUA" ../../lua54bc/dump.lua stores.lua "$cdir/stores.luac" full) &&
         NFCAST_COUNT_LINES="$cdir/stores.bc.cg" NFCXX_BACKEND=$be "$cdir/driver" "$cdir/stores.luac" > "$out/stores.bc.out" &&
         cmp -s "$out/stores.out" "$out/stores.bc.out" && python3 -I tests/ast/counts/stores.py "$cdir/stores.bc.cg"; then
        echo "ok   $be ast bytecode store counts: the same bytes per line as the AST interpreter's"
      else
        echo "FAIL $be ast bytecode store counts"; fail=1
      fi
    fi
  fi
  # The SQL machine's counts per instruction: the count build once more with the machine, SQLite and the driver with the sql library.
  if [ -x "$cdir/driver" ]; then
    if ! NFCXX_BACKEND=$be scripts/setup-sqlvm.sh > "$cdir/sqlvm.log" 2>&1 && [ ! -f build/sqlite/src/sqlite3.c ]; then
      echo "skip $be ast sql counts: no SQLite source (scripts/setup-sqlite.sh --src-only)"
    else
      sobjs=("$cdir/sql_machine.o" "$cdir/sql_driver.o"); sbad=0
      job "$cdir/sql_machine.o" env NFCXX_BACKEND=$be ./nfcxx -c -O2 -DNFCAST_COUNT_NODES -I lib/ast -I build/sqlvm/src lib/ast/nfcast_sqlvm.cpp -o "$cdir/sql_machine.o"
      job "$cdir/sql_driver.o" env NFCXX_BACKEND=$be ./nfcxx -c -O2 -I lib/ast -I build/sqlvm/src tests/ast/sqlvm/driver.cpp -o "$cdir/sql_driver.o"
      jobs_ok "${sobjs[@]}" || sbad=1
      for o in "${cobjs[@]}"; do [ "$(basename "$o")" = driver.o ] || sobjs+=("$o"); done
      if [ $sbad = 0 ] && NFCXX_BACKEND=$be ./nfcxx "${sobjs[@]}" "build/sqlvm/$be/nfcast_sqlvm_shim.o" -o "$cdir/sqldriver" -lpthread -ldl -lm > "$cdir/sqllink.log" 2>&1 &&
         (cd tests/ast/counts && NFCAST_COUNT_LINES="$cdir/sql.cg" "$cdir/sqldriver" sql.lua > "$out/sql.out") &&
         python3 -I tests/ast/counts/lines.py sql "$cdir/sql.cg" "$out/sql.out"; then
        echo "ok   $be ast sql counts: each instruction of the statements of tests/ast/counts/sql.lua, with the column and record bytes"
      else
        echo "FAIL $be ast sql counts"; head -10 "$cdir"/sql*.log | grep -v prelinker; fail=1
      fi
      if [ -x "$cdir/sqldriver" ] &&
         (cd tests/ast/counts && NFCAST_COUNT_LINES="$cdir/guest_sql.cg" "$cdir/sqldriver" guest_sql.lua > "$out/guest_sql.out") &&
         python3 -I tests/ast/counts/guest.py sql "$cdir/guest_sql.cg" "$out/guest_sql.out"; then
        echo "ok   $be ast sql key counts: the keys, built-in functions, deletes and trigger bytes of tests/ast/counts/guest_sql.lua"
      else
        echo "FAIL $be ast sql key counts"; fail=1
      fi
    fi
    # The bytes a host reports (State::report_bytes): counted in the count build, nothing in the default one.
    hobjs=(); for o in "${cobjs[@]}"; do [ "$(basename "$o")" = driver.o ] || hobjs+=("$o"); done
    dobjs=(); for o in "${drv[@]}"; do [ "$(basename "$o")" = driver.o ] || dobjs+=("$o"); done
    if NFCXX_BACKEND=$be ./nfcxx -c -O2 -I lib/ast tests/ast/counts/guest.cpp -o "$cdir/guest.o" > "$cdir/guest.o.log" 2>&1 &&
       NFCXX_BACKEND=$be ./nfcxx "${hobjs[@]}" "$cdir/guest.o" -o "$cdir/guest" > "$cdir/guest.link.log" 2>&1 &&
       NFCXX_BACKEND=$be ./nfcxx "${dobjs[@]}" "$cdir/guest.o" -o "$out/guest" >> "$cdir/guest.link.log" 2>&1 &&
       NFCAST_COUNT_LINES="$cdir/guest.cg" "$cdir/guest" > "$out/guest.out" &&
       python3 -I tests/ast/counts/guest.py host "$cdir/guest.cg" &&
       NFCAST_COUNT_LINES="$out/guest0.cg" "$out/guest" > "$out/guest0.out" && [ ! -e "$out/guest0.cg" ] &&
       cmp -s "$out/guest.out" "$out/guest0.out" &&
       NFCAST_COUNT_LINES="$cdir/guest.t.cg" NFCAST_TIER_COUNT=1 NFCAST_TIER=sync NFCAST_TIER_THRESHOLD=10 NFCAST_TIER_CACHE="$out/tcache/guest" NFCXX_BACKEND=$be "$cdir/guest" > "$out/guest.t.out" 2> "$out/guest.t.err" &&
       python3 -I tests/ast/counts/guest.py host "$cdir/guest.t.cg" && cmp -s "$out/guest.out" "$out/guest.t.out" &&
       grep -q "native_calls=0 .*line 14: ineligible: a call of 'tap', a native, in a count run; line 18: compiled" "$out/guest.t.err" &&
       NFCAST_TIER=sync NFCAST_TIER_THRESHOLD=10 NFCAST_TIER_CACHE="$out/tcache/guest" NFCXX_BACKEND=$be "$cdir/guest" > "$out/guest.t.out" 2> "$out/guest.t.err" &&
       ! grep -q " native_calls=0 " "$out/guest.t.err"; then
      echo "ok   $be ast host byte counts: what natives and host objects report (tests/ast/counts/guest.cpp), also beside the C tier, nothing in the default build"
    else
      echo "FAIL $be ast host byte counts"; head -10 "$cdir"/guest*.log | grep -v prelinker; fail=1
    fi
    # The bytes of the JIT's counters (docs/notes/ast.md, "JIT counts") against the count build's, on one program: exact figures for
    # both. And with the line counts no compiled tier runs, so that the file has the whole program.
    jb() { (cd tests/ast/counts && env NFCXX_BACKEND=$be NFCAST_TIER=sync NFCAST_TIER_THRESHOLD=100 NFCAST_TIER_CACHE="$out/tcache/jitbytes" "$@"); }
    if jb NFCAST_COUNT_LINES="$cdir/jitbytes.cg" "$cdir/driver" --stats --jit jitbytes.lua > "$out/jitbytes.out" 2> "$out/jitbytes.err" &&
       grep -q " compiles=0 " "$out/jitbytes.err" && grep -q "jit_compiled=0 " "$out/jitbytes.err" &&
       python3 -I tests/ast/counts/lines.py jitinterp "$cdir/jitbytes.cg" &&
       jb NFCAST_JIT_COUNT="$out/jitbytes.cg" "$out/driver" --stats --jit jitbytes.lua > "$out/jitbytes.jit.out" 2> "$out/jitbytes.jit.err" &&
       cmp -s "$out/jitbytes.out" "$out/jitbytes.jit.out" && grep -q " compiles=0 " "$out/jitbytes.jit.err" &&
       python3 -I tests/ast/counts/lines.py jit "$out/jitbytes.cg"; then
      echo "ok   $be ast jit byte counts: the JIT's bytes per line of tests/ast/counts/jitbytes.lua are the interpreter's, no tier taking work over"
    else
      echo "FAIL $be ast jit byte counts"; cat "$out/jitbytes.err" "$out/jitbytes.jit.err" 2>/dev/null; fail=1
    fi
    # A merged count run (docs/notes/ast.md, "Counts per line", "With the JIT"): the JIT takes the loops over, and the line file
    # still has every line's bytes.
    if jb NFCAST_COUNT_LINES="$cdir/jitbytes.m.cg" NFCAST_JIT_COUNT="$out/jitbytes.mj.cg" "$cdir/driver" --stats --jit jitbytes.lua > "$out/jitbytes.m.out" 2> "$out/jitbytes.m.err" &&
       cmp -s "$out/jitbytes.out" "$out/jitbytes.m.out" && grep -q " compiles=0 " "$out/jitbytes.m.err" && grep -q "jit_compiled=6 " "$out/jitbytes.m.err" &&
       python3 -I tests/ast/counts/lines.py jitinterp "$cdir/jitbytes.m.cg" &&
       jb NFCAST_COUNT_LINES="$cdir/merged.i.cg" "$cdir/driver" merged.lua > "$out/merged.i.out" 2> "$out/merged.i.err" &&
       jb NFCAST_COUNT_LINES="$cdir/merged.cg" NFCAST_JIT_COUNT="$out/merged.j.cg" "$cdir/driver" --stats --jit merged.lua > "$out/merged.out" 2> "$out/merged.err" &&
       cmp -s "$out/merged.i.out" "$out/merged.out" && grep -q " compiles=0 " "$out/merged.err" && grep -q "jit_compiled=6 " "$out/merged.err" &&
       jb NFCAST_JIT_COUNT="$out/merged.plain.cg" "$out/driver" --jit merged.lua > "$out/merged.plain.out" 2> "$out/merged.plain.err" &&
       python3 -I tests/ast/counts/merged.py "$cdir/merged.i.cg" "$cdir/merged.cg" "$out/merged.plain.cg"; then
      echo "ok   $be ast merged counts: the line counts beside the JIT have the bytes of a run with no tier, and the loops' instructions as Mi"
    else
      echo "FAIL $be ast merged counts"; cat "$out/jitbytes.m.err" "$out/merged.err" 2>/dev/null; fail=1
    fi
    # The C tier taking part in a count run (docs/notes/ast.md, "Counts per line", "The C tier"): the bytes of tier.lua's lines are those
    # of a run with no tier, one function run and one loop abandoned half way among them. The default build ignores the switch: it runs
    # in the same cache and must find nothing there, and what it generates is the same text with the switch and without.
    # (On the tier's IL route, NFCAST_TIER_JIT=il, there is no C++ to look for the counting in.)
    tc() { (cd tests/ast/counts && env NFCXX_BACKEND=$be NFCAST_TIER=sync NFCAST_TIER_THRESHOLD=10 NFCAST_TIER_CACHE="$out/tcache/tiercount" "$@" tier.lua); }
    if tc NFCAST_COUNT_LINES="$cdir/tier.i.cg" "$cdir/driver" --stats > "$out/tier.i.out" 2> "$out/tier.i.err" &&
       grep -q " compiles=0 " "$out/tier.i.err" &&
       tc NFCAST_COUNT_LINES="$cdir/tier.cg" NFCAST_TIER_COUNT=1 "$cdir/driver" --stats > "$out/tier.out" 2> "$out/tier.err" &&
       cmp -s "$out/tier.i.out" "$out/tier.out" && grep -q " aborts=1)" "$out/tier.err" && grep -q "^tier-osr: runs=10 bailouts=1 " "$out/tier.err" &&
       ! grep -q " calls=0 " "$out/tier.err" && { [ "${NFCAST_TIER_JIT:-}" = il ] || [ "$(cat "$out"/tcache/tiercount/*.cpp | grep -c '++cx->fv')" -gt 0 ]; } &&
       tc NFCAST_COUNT_LINES="$cdir/tier.j.cg" NFCAST_JIT_COUNT="$out/tier.jj.cg" NFCAST_TIER_COUNT=1 "$cdir/driver" --jit --stats > "$out/tier.j.out" 2> "$out/tier.j.err" &&
       cmp -s "$out/tier.i.out" "$out/tier.j.out" && grep -q " jit_compiled=1 " "$out/tier.j.err" &&
       python3 -I tests/ast/counts/tier.py "$cdir/tier.i.cg" "$cdir/tier.cg" "$cdir/tier.j.cg" &&
       tc NFCAST_COUNT_LINES="$out/tier0.cg" NFCAST_TIER_COUNT=1 "$out/driver" --stats > "$out/tier.0.out" 2> "$out/tier.0.err" &&
       cmp -s "$out/tier.i.out" "$out/tier.0.out" && [ ! -e "$out/tier0.cg" ] && grep -q " cache_hits=0 " "$out/tier.0.err" &&
       tc "$out/driver" --stats > "$out/tier.0.out" 2> "$out/tier.0.err" && grep -q " compiles=0 " "$out/tier.0.err"; then
      echo "ok   $be ast tier counts: with the C tier counting, the bytes of the lines of tests/ast/counts/tier.lua are those of a run with no tier"
    else
      echo "FAIL $be ast tier counts"; cat "$out"/tier.*err 2>/dev/null; fail=1
    fi
    # tools/prof/prof2sql.c on that file (needs SQLite's library)
    rm -f "$out/merged.db" "$out/tier.db"
    if printf '#include <sqlite3.h>\nint main(void) { return 0; }\n' | gcc -x c - -lsqlite3 -o "$out/has_sqlite" 2>/dev/null; then
      if gcc -std=c11 -O2 -Wall -Wextra -Werror tools/prof/prof2sql.c -lsqlite3 -o "$out/prof2sql" &&
         "$out/prof2sql" "$cdir/merged.cg" "$out/merged.db" --size 1000 > /dev/null &&
         python3 -I tests/ast/counts/merged.py db "$cdir/merged.cg" "$out/merged.db" &&
         "$out/prof2sql" "$cdir/tier.cg" "$out/tier.db" --size 1000 > /dev/null &&
         python3 -I tests/ast/counts/tier.py db "$cdir/tier.cg" "$out/tier.db"; then
        echo "ok   $be ast merged counts in prof2sql: node evaluations, machine instructions and the C tier's passes in columns of their own"
      else
        echo "FAIL $be ast merged counts in prof2sql"; fail=1
      fi
    fi
  fi
  [ $cnt_ok = 1 ] && echo "ok   $be ast node counts: tests/ast/counts/loop.lua makes 28 node evaluations in the count build (-DNFCAST_COUNT_NODES), 0 in the default build"
  # Lua 5.4 binary chunks (docs/notes/ast.md, "Bytecode"): the reference Lua dumps each program, and the driver runs the dump.
  if [ -z "${LUA:-}" ] || ! "$LUA" -v 2>&1 | grep -q '^Lua 5\.4\.9\b'; then
    echo "skip $be ast bytecode: set LUA to a Lua 5.4.9 interpreter"
    continue
  fi
  repo=$PWD; bcdir=$out/bc; mkdir -p "$bcdir"; bn=0; bfail=0
  for lua in tests/ast/cases/*.lua tests/ast/bytecode/cases/*.lua; do
    name=$(basename "$lua" .lua); dir=$(dirname "$lua"); chunk=$bcdir/$name.luac
    if ! (cd "$dir" && "$LUA" "$repo/tests/lua54bc/dump.lua" "$name.lua" "$chunk" full); then
      echo "FAIL $be ast bytecode: string.dump of $name"; fail=1; bfail=1; continue
    fi
    for cfg in "" "NFCAST_GC_STRESS=1" "NFCAST_TIER=sync NFCAST_TIER_THRESHOLD=1"; do
      if ! (cd "$dir" && env $cfg NFCXX_BACKEND=$be "$out/driver" "$chunk" > "$bcdir/$name.out" 2> "$bcdir/$name.err") ||
         ! cmp -s "$bcdir/$name.out" "$dir/$name.out"; then
        echo "FAIL $be ast bytecode $name ${cfg:-plain}"; diff "$dir/$name.out" "$bcdir/$name.out" | head -10; head -5 "$bcdir/$name.err"; fail=1; bfail=1
      fi
    done
    bn=$((bn + 1))
  done
  # The stack functions in a bytecode frame, and in a source chunk (which has none).
  if (cd tests/ast/bytecode && "$LUA" "$repo/tests/lua54bc/dump.lua" stack.lua "$bcdir/stack.luac" full) &&
     NFCXX_BACKEND=$be "$out/driver" "$bcdir/stack.luac" > "$bcdir/stack.out" 2> "$bcdir/stack.err" &&
     cmp -s "$bcdir/stack.out" tests/ast/bytecode/stack.out; then :; else
    echo "FAIL $be ast bytecode stack"; diff tests/ast/bytecode/stack.out "$bcdir/stack.out" | head -10; head -5 "$bcdir/stack.err"; fail=1; bfail=1
  fi
  if (cd tests/ast/bytecode && NFCXX_BACKEND=$be "$out/driver" stack_source.lua > "$bcdir/stack_source.out" 2> "$bcdir/stack_source.err") &&
     cmp -s "$bcdir/stack_source.out" tests/ast/bytecode/stack_source.out; then :; else
    echo "FAIL $be ast stack_source"; diff tests/ast/bytecode/stack_source.out "$bcdir/stack_source.out" | head -10; fail=1; bfail=1
  fi
  # The refusal: an opcode outside the subset (TBC) fails the load with its name, before anything runs.
  if (cd tests/ast/bytecode && "$LUA" "$repo/tests/lua54bc/dump.lua" refuse.lua "$bcdir/refuse.luac" full) &&
     ! NFCXX_BACKEND=$be "$out/driver" "$bcdir/refuse.luac" > "$bcdir/refuse.out" 2> "$bcdir/refuse.err" &&
     grep -q "refused: opcode TBC" "$bcdir/refuse.err"; then :; else
    echo "FAIL $be ast bytecode refusal"; head -3 "$bcdir/refuse.err"; fail=1; bfail=1
  fi
  [ $bfail = 0 ] && echo "ok   $be ast bytecode: $bn chunks equal to Lua 5.4.9 (plain, with forced collection, and with the tier at threshold 1); stack access and the refusal checked"
done
exit $fail
