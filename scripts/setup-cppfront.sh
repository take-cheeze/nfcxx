#!/usr/bin/env bash
# Build cppfront (Herb Sutter's Cpp2 to C++1 translator, Apache 2.0, https://github.com/hsutter/cppfront) into build/cppfront,
# for nfcxx's .cpp2 inputs (experimental: docs/notes/cpp2.md). The source is a shallow clone of the pinned commit (v0.8.2)
# in build/cppfront-src; CPPFRONT_SRC names a checkout to use instead (no clone), CPPFRONT_REPO another remote.
# The pin is not a submodule, so a fresh checkout and CI do not fetch it unless a .cpp2 build asks for it.
# CXX (default c++) builds it; cppfront is one C++20 file, so the host compiler is enough.
exec "$(dirname "$0")/setup-cppfront.rb" "$@"
