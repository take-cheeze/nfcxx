#!/usr/bin/env bash
# nfcpoly: build the host test (tests/poly/host.cpp with lib/poly/nfcpoly.cpp and the language backends) with nfcxx and run
# it, per back end. Ruby is nfcast-rb (lib/poly/nfcpoly_rb.cpp: the engine is a shared library built once by
# scripts/setup-poly-rb.sh, for both back ends). The other languages' interpreters are built per back end, unpatched, by
# scripts/setup-poly-lua.sh (Lua with ldo.c as C++); JavaScript is nfcast-js (lib/ast/js), built from source with the host; Python is the
# system CPython (python3-config), and is skipped with a SKIP line when its development files are missing. Go is yaegi in a cgo
# shared library built by scripts/setup-poly-go.sh (one library for both back ends), skipped with a SKIP line when Go or the
# module proxy is missing. ASTro's luastro is built by scripts/setup-poly-astro.sh (ASTroGen is Ruby, the source comes from GitHub:
# a SKIP line when either is missing). PHP is tools/phpfe's lowering run by nfcast's IR interpreter, set up by
# scripts/setup-poly-php.sh (a SKIP line without the php CLI and its php-ast extension). CMake is nfcast-cmake (lib/ast/cmake),
# built from source with the host, like ast, and so is Nix, which is nfcast-nix (lib/ast/nix). See docs/notes/poly.md. Path B needs its harness (scripts/setup-pathb.sh).
#   NFCXX_BACKEND=pathb|gcc        (default: both)
#   POLY_LANGS="ruby lua python ast js go astro php cmake nix"   (default: all ten; ast is the nfcast engine, lib/ast, cmake its
#                                  CMake-language interpreter, lib/ast/cmake, and nix the Nix one, lib/ast/nix: none needs anything built)
#   POLY_GO_DIR=DIR                use the Go library in DIR instead of build/poly-go (scripts/setup-poly-go.sh)
#   POLY_OUT=DIR                   keep the built hosts as DIR/host-<backend>, DIR/ops-<backend> and DIR/sys-<backend> (to run them under valgrind: PYTHONMALLOC=malloc)
#   TEST_BIN_CACHE=DIR             keep the compiled hosts in DIR and reuse one whose command line is the same (tests/bin-cache.sh; CI)
#   POLY_PROGRAMS="host ops capi sys sql" the test programs (default: host ops capi sys json ffi protobuf flatbuffers cmake nix). capi is tests/poly/capi.c: the C API
#                                  (lib/poly/nfcpoly.h) from C, compiled by nfcc. sys is tests/poly/sys.cpp: system calls, native
#                                  library calls and native memory (lib/poly/nfcpoly_sys.cpp). json is tests/poly/json.cpp, maps and
#                                  JSON; ffi is tests/poly/ffi.cpp, the ffi module; protobuf is tests/poly/protobuf.cpp;
#                                  flatbuffers is tests/poly/flatbuffers.cpp. cmake is tests/poly/cmake.cpp, CMake scripts
#                                  with bound functions and processes run by the dependency graph (skipped when cmake is not in POLY_LANGS). nix is
#                                  tests/poly/nix.cpp, Nix expressions with bound functions and objects (likewise). sql is tests/poly/sql.cpp: SQL run by nfcast's SQLite
#                                  bytecode machine from every language (lib/poly/nfcpoly_sql.cpp); it needs scripts/setup-sqlvm.sh
#                                  (SQLite downloaded from sqlite.org and built with nfcc: minutes on Path B, cached in build/sqlvm)
cd "$(dirname "$0")/../.."
. tests/bin-cache.sh   # TEST_BIN_CACHE: the compiled hosts are kept between CI runs (tests/bin-cache.sh)
backends=${NFCXX_BACKEND:-"pathb gcc"}
langs=${POLY_LANGS:-"ruby lua python ast js go astro php cmake nix"}
programs_all=${POLY_PROGRAMS:-"host ops capi sys json ffi protobuf flatbuffers cmake nix"}
# Ruby: the mruby C API layer over the runtime (tests/mrbbc/runtime/mruby_compat) and the engine library (scripts/setup-poly-rb.sh)
rbincs=(-I tests/mrbbc/runtime/mruby_compat -I tests/mrbbc/runtime -I lib/ast/rb)
rblibs=(-Lbuild/poly-rb -lnfcrb "-Wl,-rpath,$PWD/build/poly-rb")
astsrcs=(lib/ast/nfcast_core.cpp lib/ast/nfcast_ops.cpp lib/ast/nfcast_parse.cpp lib/ast/nfcast_nodes.cpp lib/ast/nfcast_lib.cpp lib/ast/nfcast_tier.cpp lib/ast/nfcast_jit.cpp lib/ast/nfcast_jitprof.cpp lib/ast/nfcast_bytecode.cpp tools/lua54bc/lua54_chunk.cpp)
naraku=3rd/naraku/src/encoding/charset/generated/char_prop_range_unicode.h
fail=0; tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
cmakesrcs=(lib/ast/cmake/nfcast_cmake_parse.cpp lib/ast/cmake/nfcast_cmake_vm.cpp lib/ast/cmake/nfcast_cmake_cmds.cpp lib/ast/cmake/nfcast_cmake_proc.cpp lib/ast/cmake/nfcast_cmake_graph.cpp lib/ast/cmake/nfcast_cmake_gen.cpp lib/ast/cmake/nfcast_cmake_regex.cpp)
# The ffi test reads C declarations through the libclang-edg front end (lib/ffi/nfcffi.cpp runs scripts/libclang-cursors.rb):
# build it once when it is missing, as tests/ffi/run.sh does.
case " ${POLY_PROGRAMS:-host ops capi sys json ffi protobuf flatbuffers} " in
  *" ffi "*)
    [ -x build/libclang-edg/cmake/bin/cpfe ] || scripts/setup-libclang-edg.sh > "$tmp/setup-libclang-edg.log" 2>&1 || {
      echo "FAIL poly libclang-edg (setup-libclang-edg)"; tail -20 "$tmp/setup-libclang-edg.log"; exit 1; }
    ;;
esac
tsrc() { case $1 in capi) echo tests/poly/capi.c ;; *) echo tests/poly/$1.cpp ;; esac; }
for be in $backends; do
  # nfcffi (the compiler of ffi.cdef's callbacks, registered when linked: lib/ffi/nfcffi_poly.cpp) is in every host, so the ffi test
  # can call C with a script callback; it needs dlopen.
  defs=(); incs=(-I lib/poly); srcs=(lib/poly/nfcpoly_c.cpp lib/ffi/nfcffi.cpp lib/ffi/nfcffi_poly.cpp); libs=(-ldl); built=(); bad=0
  for l in $langs; do
    case $l in
      ruby)
        if ! out=$(scripts/setup-poly-rb.sh 2>&1); then echo "FAIL $be poly ruby (nfcast-rb engine build)"; tail -20 <<<"$out"; bad=1; continue; fi
        defs+=(-DTEST_RUBY); incs+=("${rbincs[@]}"); srcs+=(lib/poly/nfcpoly_rb.cpp); libs+=("${rblibs[@]}"); built+=(ruby) ;;
      lua)
        if ! out=$(NFCXX_BACKEND=$be scripts/setup-poly-lua.sh 2>&1); then echo "FAIL $be poly lua (Lua build)"; tail -20 <<<"$out"; bad=1; continue; fi
        defs+=(-DTEST_LUA); incs+=(-I build/poly-lua/$be/include); srcs+=(lib/poly/nfcpoly_lua.cpp); libs+=(build/poly-lua/$be/lib/liblua.a); built+=(lua) ;;
      js)
        # \p{...} in regular expressions takes naraku's tables, when the submodule is checked out
        [ ! -f "$naraku" ] || { defs+=(-DNFCAST_JS_NARAKU); incs+=(-I 3rd/naraku); }
        [ $be != pathb ] || defs+=(-DNFCPOLY_JS_STACK_SIZE=$((6 * 1024 * 1024)))
        defs+=(-DTEST_JS); incs+=(-I lib/ast/js); srcs+=(lib/poly/nfcpoly_js.cpp lib/ast/js/*.cpp); built+=(js) ;;
      python)
        if command -v python3-config >/dev/null && pyinc=$(python3-config --includes 2>/dev/null) && pylib=$(python3-config --ldflags --embed 2>/dev/null) &&
           [ -f "$(python3-config --includes | sed 's/^-I\([^ ]*\).*/\1/')/Python.h" ]; then
          defs+=(-DTEST_PYTHON); incs+=($pyinc); srcs+=(lib/poly/nfcpoly_python.cpp); libs+=($pylib); built+=(python)
        else
          echo "SKIP $be poly python: python3-config or Python.h not found (apt-get install python3-dev)"
        fi ;;
      ast)
        defs+=(-DTEST_AST); incs+=(-I lib/ast); srcs+=(lib/poly/nfcpoly_ast.cpp "${astsrcs[@]}"); built+=(ast) ;;
      cmake)
        defs+=(-DTEST_CMAKE); incs+=(-I lib/ast/cmake); srcs+=(lib/poly/nfcpoly_cmake.cpp "${cmakesrcs[@]}"); built+=(cmake) ;;
      nix)
        defs+=(-DTEST_NIX); incs+=(-I lib/ast/nix); srcs+=(lib/poly/nfcpoly_nix.cpp lib/ast/nix/*.cpp); libs+=(-lpthread); built+=(nix) ;;
      astro)
        out=$(NFCXX_BACKEND=$be scripts/setup-poly-astro.sh 2>&1); rc=$?
        if [ $rc = 3 ]; then echo "SKIP $be poly astro: $(tail -1 <<<"$out" | sed 's/^setup-poly-astro: //')"; continue
        elif [ $rc != 0 ]; then echo "FAIL $be poly astro (luastro build)"; tail -20 <<<"$out"; bad=1; continue; fi
        defs+=(-DTEST_ASTRO); incs+=(-I build/poly-astro/$be/include); srcs+=(lib/poly/nfcpoly_astro.cpp); libs+=(build/poly-astro/$be/lib/libluastro.a -ldl -lm -lpthread); built+=(astro) ;;
      php)
        out=$(scripts/setup-poly-php.sh 2>&1); rc=$?
        if [ $rc = 3 ]; then echo "SKIP $be poly php: $(tail -1 <<<"$out" | sed 's/^setup-poly-php: //')"; continue
        elif [ $rc != 0 ]; then echo "FAIL $be poly php (phpfe build)"; tail -20 <<<"$out"; bad=1; continue; fi
        defs+=(-DTEST_PHP); incs+=(-I lib/ast/rb -I tools/phpfe/runtime)
        srcs+=(lib/poly/nfcpoly_php.cpp lib/poly/nfcpoly_php_shim.c lib/ast/rb/nfcast_rb.cpp)
        libs+=(build/phpfe/phprt.o -rdynamic -lpcre2-8 -lsqlite3 -lmariadb -lmagic -lgd -lwebp -lcurl -lcrypto -lcrypt -largon2 -lm -ldl); built+=(php) ;;
      go)
        out=$(scripts/setup-poly-go.sh 2>&1); rc=$?
        if [ $rc = 3 ]; then echo "SKIP $be poly go: $(tail -1 <<<"$out" | sed 's/^setup-poly-go: //')"; continue
        elif [ $rc != 0 ]; then echo "FAIL $be poly go (libnfcgo build)"; tail -20 <<<"$out"; bad=1; continue; fi
        defs+=(-DTEST_GO); srcs+=(lib/poly/nfcpoly_go.cpp); godir=${POLY_GO_DIR:-$PWD/build/poly-go}; libs+=(-L"$godir" -lnfcgo "-Wl,-rpath,$godir"); built+=(go) ;;
      *) echo "FAIL poly: unknown language $l"; bad=1 ;;
    esac
  done
  [ $bad = 0 ] || { fail=1; continue; }
  [ ${#built[@]} -gt 0 ] || { echo "SKIP $be poly: no language available"; continue; }
  programs=""
  for t in $programs_all; do
    if [[ $t = cmake || $t = nix ]] && [[ " ${built[*]} " != *" $t "* ]]; then echo "SKIP $be poly/$t: $t is not in POLY_LANGS"; else programs+=" $t"; fi
  done
  sqlobjs=()
  case " $programs " in *" sql "*)
    if ! out=$(NFCXX_BACKEND=$be scripts/setup-sqlvm.sh 2>&1); then echo "FAIL $be poly sql (setup-sqlvm)"; grep -v warning <<<"$out" | tail -20; fail=1; continue; fi
    case " ${built[*]} " in *" ast "*) ;; *) incs+=(-I lib/ast); srcs+=("${astsrcs[@]}") ;; esac
    incs+=(-I build/sqlvm/src); srcs+=(lib/ast/nfcast_sqlvm.cpp lib/poly/nfcpoly_sql.cpp)
    sqlobjs=(build/sqlvm/$be/nfcast_sqlvm_shim.o -lpthread -ldl -lm) ;;
  esac
  case " $programs " in *" sys "*) srcs+=(lib/poly/nfcpoly_sys.cpp); libs+=(-ldl) ;; esac
  jobs=$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)
  need_build=0
  for t in $programs; do
    args=("${defs[@]}" "${incs[@]}" $(tsrc $t) lib/poly/nfcpoly.cpp "${srcs[@]}" "${libs[@]}" "${sqlobjs[@]}")
    cached=$(bin_cache_file "$t-$be" "NFCXX_BACKEND=$be" ./nfcxx "${args[@]}")
    eval "cached_$t=\$cached"
    if [ -n "$cached" ] && [ -x "$cached" ]; then
      cp -p "$cached" "$tmp/$t-$be"; echo "     $be poly/$t: compile skipped, program from $cached"
    else
      need_build=1
    fi
  done
  if [ "$need_build" = 1 ]; then
    objdir="$tmp/objs-$be"; mkdir -p "$objdir"
    all_srcs=(lib/poly/nfcpoly.cpp "${srcs[@]}")
    for t in $programs; do [ -x "$tmp/$t-$be" ] || all_srcs+=($(tsrc $t)); done
    pids=()
    for f in "${all_srcs[@]}"; do
      obj="$objdir/$(printf '%s' "$f" | tr '/' '_').o"
      while [ "$(jobs -rp | wc -l)" -ge "$jobs" ]; do sleep 0.05; done
      drv=./nfcxx std=(); case $f in *.c) drv=./nfcc ;; esac
      # nfcast's IR interpreter (php): EDG's default C++ mode crashes on it, C++17 builds it; nfcast-js is C++17
      case $f in lib/ast/rb/*|lib/ast/js/*) std=(-std=c++17) ;; lib/ast/nix/*|lib/poly/nfcpoly_nix.cpp|tests/poly/nix.cpp) std=(-std=c++20) ;; esac
      # A failure leaves a marker: `wait PID` cannot be trusted for the status, because `jobs` above may already have reaped the job.
      # The marker is there until the compile has succeeded, so a job that is killed counts as failed.
      touch "$obj.failed"
      (NFCXX_BACKEND=$be $drv -c "${std[@]}" "${defs[@]}" "${incs[@]}" "$f" -o "$obj" > "$obj.log" 2>&1 && rm "$obj.failed") &
      pids+=($!)
    done
    wait
    cbad=0
    ! ls "$objdir"/*.failed > /dev/null 2>&1 || cbad=1
    if [ "$cbad" = 1 ]; then
      echo "FAIL $be poly (compile)"; cat "$objdir"/*.log | grep -v 'prelinker' | head -40; fail=1; continue
    fi
    shared_objs=("$objdir/lib_poly_nfcpoly.cpp.o")
    for f in "${srcs[@]}"; do shared_objs+=("$objdir/$(printf '%s' "$f" | tr '/' '_').o"); done
    for t in $programs; do
      [ -x "$tmp/$t-$be" ] && continue
      tobj="$objdir/$(printf '%s' "$(tsrc $t)" | tr '/' '_').o"
      if ! out=$(NFCXX_BACKEND=$be ./nfcxx "$tobj" "${shared_objs[@]}" "${libs[@]}" "${sqlobjs[@]}" -o "$tmp/$t-$be" 2>&1); then
        echo "FAIL $be poly/$t (link)"; grep -v 'prelinker' <<<"$out" | head -40; fail=1; continue 2
      fi
      eval "cached=\$cached_$t"
      [ -z "$cached" ] || bin_cache_store "$tmp/$t-$be" "$cached"
    done
  fi
  rm -f "$tmp"/run-*.rc
  pids=()
  for t in $programs; do
    [ -x "$tmp/$t-$be" ] || continue
    [ -z "${POLY_OUT:-}" ] || { mkdir -p "$POLY_OUT" && cp "$tmp/$t-$be" "$POLY_OUT/$t-$be"; }
    # (a failure until the job has written its result: a job that is killed must not go unnoticed)
    echo "the job ended without a result" > "$tmp/run-$t.out"; echo 1 > "$tmp/run-$t.rc"
    (rc=0; out=$("$tmp/$t-$be" tests/poly/sql 2>&1) || rc=$?; printf '%s\n' "$out" > "$tmp/run-$t.out"; echo "$rc" > "$tmp/run-$t.rc") &
    pids+=($!)
  done
  for p in "${pids[@]}"; do wait "$p" 2>/dev/null || true; done
  for t in $programs; do
    [ -f "$tmp/run-$t.rc" ] || continue
    if [ "$(cat "$tmp/run-$t.rc")" = 0 ]; then
      echo "ok   $be poly/$t [${built[*]}]: $(tail -1 "$tmp/run-$t.out")"
    else
      # A test's section lines ("-- ...") alone can be more than the log shows: the failed checks and the messages of a crash are
      # the other lines, and the last lines say how far the program came. Above 128, the status is 128 + the signal.
      echo "FAIL $be poly/$t [${built[*]}] (exit status $(cat "$tmp/run-$t.rc"))"; fail=1
      grep -v '^-- ' "$tmp/run-$t.out" | head -60
      echo "     last lines:"; tail -20 "$tmp/run-$t.out"
    fi
  done
done
exit $fail
