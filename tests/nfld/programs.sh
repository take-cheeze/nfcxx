#!/usr/bin/env bash
# Programs that others wrote, linked by nfld (scripts/nfld.rb) and by the system's linker: what they do is the same.
# The native build links them when it is fresh.   bash tests/nfld/programs.sh
# NFLD_REQUIRE_NATIVE=1: a missing native build is a failure; NFLD_REQUIRE_TOOLS (lib.sh): also Lua's sources are then required.
set -u
here=$(cd "$(dirname "$0")" && pwd -P); repo=$(cd "$here/../.." && pwd -P)
case "$(uname -sm)" in "Linux x86_64" | "Linux aarch64") ;; *) echo "nfld programs: skipped (Linux x86-64 and arm64 only)"; exit 0 ;; esac
. "$here/lib.sh"
if [ -n "$native" ]; then export NFCXX_NFLD_BACKEND=mrbbc
elif [ -n "${NFLD_REQUIRE_NATIVE:-}" ]; then bad "no fresh native build (bundle exec ruby scripts/setup-mrbbc-scripts.rb --script=nfld)"
fi
jobs=$(nproc)

# ---- tools/pathb-cg, the repository's code generator, with the assembler it calls (as scripts/pathb-cg.rb builds it): its output for
# its own tests is compared
mkdir cg && for f in "$repo"/tools/pathb-cg/*.cpp "$repo"/tools/qbe-as/*.cpp; do
  case $f in */qbe-as/main.cpp|*/qbe-as/lib.cpp) continue ;; esac
  dir=${f%/*}; printf '%s\0%s\0' "$f" "${dir##*/}-$(basename "$f" .cpp).o"
done | (cd cg && xargs -0 -P "$jobs" -n 2 sh -c 'exec g++ -std=c++17 -O1 -g -fPIC -ffunction-sections -fdata-sections -c "$0" -o "$1"') ||
  bad "compile tools/pathb-cg"
run_cg() { # PROGRAM: what it makes of each test
  for il in "$repo"/tests/pathb-cg/cases/*.ssa; do "$1" "$il" 2>&1; echo "exit $?"; done | sha256sum
}
g++ -o cg-ref cg/*.o || bad "pathb-cg: the system's linker"
# (atomic.ssa is for other processors: an error)
want=$(run_cg ./cg-ref)
says "pathb-cg compiles its tests" "1" sh -c "for il in '$repo'/tests/pathb-cg/cases/*.ssa; do ./cg-ref \$il > cg.s 2>&1 && [ -s cg.s ] || echo \$il; done | wc -l"
for mode in "" -static -static-pie "-no-pie -Wl,--gc-sections" "-s -Wl,--gc-sections,--build-id" -Wl,-O0,--threads=1; do
  # shellcheck disable=SC2086
  g++ "${nfld[@]}" $mode -o cg-new cg/*.o && says "pathb-cg $mode" "$want" run_cg ./cg-new || bad "pathb-cg $mode: link"
done
g++ "${nfld[@]}" -r -o cg-all.o cg/*.o && g++ "${nfld[@]}" -o cg-new cg-all.o && says "pathb-cg -r" "$want" run_cg ./cg-new || bad "pathb-cg -r"
g++ -o cg-new cg-all.o && says "pathb-cg -r, then the system's linker" "$want" run_cg ./cg-new || bad "pathb-cg -r, then the system's linker"
# (what debuggers read: the functions and their lines)
g++ "${nfld[@]}" -o cg-new cg/*.o
lines() { nm -C "$1" | awk '$2 ~ /[Tt]/ && $3 ~ /^[a-z]/ { print $1 }' | head -400 | addr2line -Cfe "$1"; }
[ "$(lines cg-ref | sha256sum)" != "$(: | sha256sum)" ] && says "pathb-cg: functions and lines" "$(lines cg-ref | sort)" sh -c "$(declare -f lines); lines cg-new | sort" ||
  bad "pathb-cg: no lines"

# ---- Lua 5.4 (MIT): an interpreter that loads C modules, which use its names (-rdynamic), and one of an archive
pin=312b9efaa1061c2c4cad08554dbc1351c3270eef   # lua/lua tag v5.4.9, as tests/realworld/run_lua.sh
src=$repo/build/realworld/lua
if [ "$(git -C "$src" rev-parse -q --verify "$pin^{commit}" 2> /dev/null)" != "$pin" ]; then
  mkdir -p "$src" && git -C "$src" init -q && git -C "$src" fetch -q --depth 1 https://github.com/lua/lua "$pin" ||
    { [ -z "${NFLD_REQUIRE_TOOLS:-}" ] || bad "fetch Lua"; src=; }
fi
if [ -n "$src" ]; then
  mkdir lua && git -C "$src" archive "$pin" | tar -x -C lua && rm -f lua/luac.c lua/ltests.c lua/onelua.c
  (cd lua && printf '%s\0' *.c | xargs -0 -P "$jobs" -n 1 gcc -O2 -g -fPIC -DLUA_USE_LINUX -c) || bad "compile Lua"
  cat > triple.c <<'END'
#include "lua.h"
#include "lauxlib.h"
static int triple(lua_State *L) { lua_pushinteger(L, 3 * luaL_checkinteger(L, 1)); return 1; }
int luaopen_triple(lua_State *L) { lua_pushcfunction(L, triple); return 1; }
END
  gcc -O2 -fPIC -Ilua -c triple.c && gcc "${nfld[@]}" -shared -o triple.so triple.o || bad "a Lua module"
  gcc "${nfld[@]}" -rdynamic -o lua-new lua/*.o -lm -ldl || bad "Lua: link"
  says "Lua" "lua-ok	27	6765	Lua 5.4" ./lua-new "$repo/tests/realworld/lua_test.lua"
  says "Lua with a C module" "42 false" env LUA_CPATH='./?.so' ./lua-new -e 'local t = require "triple"; print(t(14) .. " " .. tostring(pcall(t, "x")))'
  ar rcs liblua.a $(ls lua/*.o | grep -v '/lua\.o$')
  gcc "${nfld[@]}" -static -o lua-static lua/lua.o -L. -llua -lm 2> /dev/null && says "Lua -static of an archive" "lua-ok	27	6765	Lua 5.4" ./lua-static "$repo/tests/realworld/lua_test.lua" || bad "Lua -static"
  gcc "${nfld[@]}" -shared -Wl,-soname,liblua.so -o liblua.so $(ls lua/*.o | grep -v '/lua\.o$') -lm -ldl && gcc "${nfld[@]}" -o lua-shared lua/lua.o -L. -l:liblua.so -Wl,-rpath,'$ORIGIN' &&
    says "Lua of a shared library" "lua-ok	27	6765	Lua 5.4" ./lua-shared "$repo/tests/realworld/lua_test.lua" || bad "Lua -shared"
fi

# ---- the instrumented programs of gcc and clang
cat > san.c <<'END'
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(int argc, char **argv) { char *p = malloc(8); strcpy(p, "fine"); if (argc > 1) p[8] = 1; puts(p); free(p); return 0; }
END
protection=-fcf-protection=full; [ "$arch" != aarch64 ] || protection=-mbranch-protection=standard
for cc in gcc clang; do
  command -v $cc > /dev/null || continue
  for flags in -fsanitize=address,undefined -fsanitize=thread --coverage "-fstack-protector-all $protection"; do
    rm -f ./*.gcda ./*.gcno # (gcc and clang name san-ref's alike, and neither adds to the other's)
    # shellcheck disable=SC2086
    $cc $flags -o san-ref san.c 2> /dev/null || { echo "nfld programs: $cc $flags is not installed"; continue; }
    # shellcheck disable=SC2086
    $cc "${nfld[@]}" $flags -o san san.c && says "$cc $flags" "$(./san-ref 2>&1)" ./san || bad "$cc $flags"
    case $flags in
    *address*) ./san x 2>&1 | grep -q heap-buffer-overflow && ok || bad "$cc $flags: finds nothing" ;;
    *coverage*) [ -s san.gcda ] || [ -s san-san.gcda ] && ok || bad "$cc $flags: writes no counts" ;;
    esac
  done
done
gcc "${nfld[@]}" -pg -o san san.c && ./san > /dev/null && [ -s gmon.out ] && ok || bad "gcc -pg"

echo "nfld programs: $pass passed, $fail failed"
[ "$fail" = 0 ]
