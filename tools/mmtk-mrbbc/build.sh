#!/usr/bin/env bash
# Builds the MMTk binding of the mrbbc runtime (docs/notes/mrbbc-mmtk.md) and prints the archive to link.
#   tools/mmtk-mrbbc/build.sh [cargo]   rustc through cargo: target/release/libmmtk_mrbbc.a (needs crates.io the first time)
#   tools/mmtk-mrbbc/build.sh mrustc    mrustc (scripts/setup-mrustc.sh), the crates' C compiled by nfcc: see mrustc.sh
#   tools/mmtk-mrbbc/build.sh monomir   mrustc's monomorphised MIR through Path B and QBE, crate by crate: see monomir.sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
case ${1:-cargo} in
  cargo)
    (cd "$here" && cargo build --release --locked -q) >&2
    echo "$here/target/release/libmmtk_mrbbc.a"
    ;;
  mrustc) exec "$here/mrustc.sh" ;;
  monomir) exec "$here/monomir.sh" ;;
  *) echo "usage: $0 [cargo|mrustc|monomir]" >&2; exit 2 ;;
esac
