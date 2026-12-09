#!/usr/bin/env bash
# Build the QuickJS-NG that lib/poly (nfcpoly_js.cpp) embeds into build/poly-js/<backend>/:
#   lib/libquickjs.a   the engine: quickjs.c, dtoa.c, libregexp.c, libunicode.c
#   include/           quickjs.h; give the host program -I build/poly-js/<backend>/include
# QuickJS reports errors as return values (JS_EXCEPTION), never with setjmp/longjmp or a throw, so every file is plain C
# built by nfcc: no C++ build is needed (unlike mruby and Lua). Not built: quickjs-libc.c, qjs.c, qjsc.c. A script gets
# no files, no `os`, no `std`, no module loader, and no timers unless the host binds them.
# QuickJS is compiled without -D_GNU_SOURCE (its CMakeLists defines it, but nothing in the sources needs it on Linux).
#   NFCXX_BACKEND=pathb|gcc   back end of the C compiler (default pathb); one build tree per back end
#   FORCE=1                   rebuild even if the library is newer than this script
# Needs flock and ar; the gcc back end needs gcc, Path B the harness (scripts/setup-pathb.sh). The
# source is fetched from GitHub at the pin and built unmodified. Its interpreter loop uses computed goto (`goto *`
# after each of about 250 opcodes): Path B compiles it with one shared dispatch switch (docs/notes/pathb-computed-goto.md).
exec "$(dirname "$0")/setup-poly-js.rb" "$@"
