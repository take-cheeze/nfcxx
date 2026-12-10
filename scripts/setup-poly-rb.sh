#!/usr/bin/env bash
# Build the Ruby engine that lib/poly (nfcpoly_rb.cpp) embeds into build/poly-rb/: libnfcrb.so (the mrbbc runtime and
# nfcast-rb's World behind a C interface) and mrbbc_lower. See scripts/setup-poly-rb.rb and docs/notes/poly.md.
exec ruby "$(dirname "$0")/setup-poly-rb.rb" "$@"
