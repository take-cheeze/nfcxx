#!/usr/bin/env bash
# Build the Lua that lib/poly (nfcpoly_lua.cpp) embeds, with C++ exceptions, into build/poly-lua/<backend>/:
#   lib/liblua.a   the Lua 5.4 core and the base, coroutine, table, string, math and utf8 libraries
#   include/       lua.h, luaconf.h, lauxlib.h, lualib.h; give the host program -I build/poly-lua/<backend>/include
# Lua has two ways to raise an error: longjmp, or, when the file is compiled as C++, throw. ldo.c is the only file that
# does either, so it is built as C++ by nfcxx (in a generated wrapper that includes it inside extern "C") and every other
# file as C by nfcc: a Lua error is then a throw on EDG's exception runtime, the one the host's throw and catch use, and it
# runs the destructors of the C++ frames it crosses. See docs/notes/poly.md.
# Not built: lua.c, luac.c, linit.c (it would open io, os, package, debug), liolib.c, loslib.c, loadlib.c, ldblib.c. A script
# gets no files, no os.exit and no clock unless the host binds them.
#   NFCXX_BACKEND=pathb|gcc   back end of both compilers (default pathb); one build tree per back end
#   FORCE=1                 rebuild even if the library is newer than this script
# Needs EDG (scripts/setup-edg.sh) and, for the pathb back end, the Path B harness (scripts/setup-pathb.sh). The Lua source
# is fetched from GitHub at the pin below, unpatched.
exec "$(dirname "$0")/setup-poly-lua.rb" "$@"
