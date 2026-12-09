#!/usr/bin/env bash
# Build the ASTro luastro interpreter that lib/poly (nfcpoly_astro.cpp) embeds, into build/poly-astro/<backend>/:
#   lib/libluastro.a   luastro (sample/luastro of ko1/astro: a Lua 5.4 subset on ASTro's generated AST interpreter) as a library:
#                      lib/poly/nfcpoly_astro_shim.c (luastro's main.c without the command line) and the generated node.c
#   include/           nfcpoly_astro_shim.h; give the host program -I build/poly-astro/<backend>/include, and link
#                      -ldl -lm -lpthread after the library
# The evaluator is generated from node.def by ASTroGen (Ruby), the same way tests/realworld/run_astro.sh does it, with the same two
# patches, applied to a copy (the clone stays at the pin): Ruby 3.4's implicit `it` becomes `_1` (the host may have Ruby 3.3), and the
# `;;` that ASTroGen writes between allocator declarations (not ISO C) becomes a newline. docs/notes/astro.md.
#   NFCXX_BACKEND=pathb|gcc   back end of the C compiler (default pathb); one build tree per back end
#   FORCE=1                 rebuild even if the library is newer than this script and the shim
# Exit status: 0 built (or up to date); 3 cannot be built here (no ruby, ko1/astro cannot be fetched): tests/poly/run.sh reports a
# SKIP; 1 the build failed. Needs EDG's nfcc toolchain (scripts/setup-pathb.sh for the pathb back end).
exec "$(dirname "$0")/setup-poly-astro.rb" "$@"
