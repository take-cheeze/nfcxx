#!/usr/bin/env bash
# libclang-edg: build a cpfe whose back end is be/nfcxx_decl.c (it lists the declarations of the primary file)
# instead of EDG's C++-generating back end. Same view-of-the-submodule approach as scripts/setup-pathb.sh: 3rd/edg
# is not modified; build/libclang-edg/tree links to it and replaces only the files below.
#   src/CMakeLists.txt                 nfcxx_decl.c added to CORE_FRONT_END_SOURCE_FILES; cp_gen_be.c's back_end renamed
#   cmake/macro-conf/nfcxx-libclang/   EDG's C++ back-end configuration (BACK_END_IS_CP_GEN_BE=1, no IL lowering).
#                                      That configuration keeps the source sequence lists (declarations in source
#                                      order, with their scopes) and the per-class member lists, which the back end
#                                      reads. EDG rejects those lists together with IL lowering.
#   src/nfcxx-so/                      the same front end and back end again, as position-independent code with
#                                      EDG_MAIN=nfcxx_edg_main (EDG's callable front end, basics.h) and the entry point
#                                      be/nfcxx_edg_entry.c: the archive libedgfe-pic.a that scripts/build-libclang-edg.rb
#                                      links into libclang-edg.so, which then runs the front end in-process.
# Result: build/libclang-edg/cmake/bin/cpfe (scripts/libclang-cursors.rb runs it; lib/libclang-edg runs that when it is
# built without the archive) and build/libclang-edg/cmake/src/nfcxx-so/libedgfe-pic.a.
#   LIBCLANG_EDG_IN_PROCESS=0   build cpfe only
exec "$(dirname "$0")/setup-libclang-edg.rb" "$@"
