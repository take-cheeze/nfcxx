#!/usr/bin/env bash
# setup-k1om.sh: the runtime for `nfcxx --target=linux_k1om` (Intel Knights Corner). Needs the k1om toolchain at
# NFCXX_K1OM_ROOT (default /opt/k1om; docs/notes/k1om.md). Builds:
#   build/edg-k1om      the EDG front end and its runtime sources, for the host (host tools only)
#   build/k1om/libC.a   EDG's C++ runtime compiled for k1om, through the same gcc-cc chain the programs use
# c99_complex.c is left out: it needs _Float16 and __bf16, which the host front end does not give GCC 5.
# Idempotent: rebuilds only when build/k1om/libC.a is missing.
exec "$(dirname "$0")/setup-k1om.rb" "$@"
