#!/usr/bin/env bash
# Build the Go interpreter that lib/poly (nfcpoly_go.cpp) embeds into build/poly-go/:
#   libnfcgo.so   yaegi (a Go interpreter written in Go) and the bridge of lib/poly/go, as a cgo c-shared library (~30 MB)
#   libnfcgo.h    the header cgo generated; scripts check that it declares the functions of lib/poly/go/nfcgo.h
# The host program is linked with -L build/poly-go -lnfcgo -Wl,-rpath,<that directory>. One library serves both back ends:
# it is Go code behind a plain C interface, and the C++ host (nfcxx, qbe or gcc) only calls into it.
# Needs Go (>= 1.24: weak pointers make the collector exact, from $GO, PATH or /usr/local/go/bin) and a C compiler for cgo, and the module proxy for the first build
# (yaegi is pinned in lib/poly/go/go.mod and go.sum; the module cache serves later builds offline).
#   FORCE=1   rebuild even if the library is newer than its sources
#   POLY_GO_DIR=DIR   build into DIR instead of build/poly-go (a private copy: build/ may be shared between checkouts)
# Exit status: 0 built (or up to date); 3 cannot be built here (no Go, Go too old, no C compiler, module proxy unreachable):
# tests/poly/run.sh reports that as a SKIP; 1 the build failed.
exec "$(dirname "$0")/setup-poly-go.rb" "$@"
