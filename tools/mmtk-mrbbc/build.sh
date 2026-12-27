#!/usr/bin/env bash
# Builds the MMTk binding of the mrbbc runtime (docs/notes/mrbbc-mmtk.md) and prints the archive to link.
#   tools/mmtk-mrbbc/build.sh [cargo]   rustc through cargo: target/release/libmmtk_mrbbc.a (needs crates.io the first time)
#   tools/mmtk-mrbbc/build.sh conservative   the same with the valid-object bits, for a runtime built with -DMRBBC_GC_CONSERVATIVE=1:
#                                       target/conservative/release/libmmtk_mrbbc.a
#   tools/mmtk-mrbbc/build.sh mrustc    mrustc (scripts/setup-mrustc.sh), its monomorphised MIR through Path B and QBE, crate
#                                       by crate: see monomir.sh (`monomir` is the same)
set -eu
here=$(cd "$(dirname "$0")" && pwd)
case ${1:-cargo} in
  cargo)
    (cd "$here" && cargo build --release --locked -q) >&2
    echo "$here/target/release/libmmtk_mrbbc.a"
    ;;
  conservative)
    (cd "$here" && cargo build --release --locked -q --features conservative --target-dir target/conservative) >&2
    echo "$here/target/conservative/release/libmmtk_mrbbc.a"
    ;;
  mrustc | monomir) exec "$here/monomir.sh" ;;
  *) echo "usage: $0 [cargo|conservative|mrustc|monomir]" >&2; exit 2 ;;
esac
