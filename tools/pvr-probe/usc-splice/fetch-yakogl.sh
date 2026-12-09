#!/bin/sh
# Checks yakogl out at the revision usc-splice is built against, into build/yakogl at the repository root
# (where Cargo.toml's path dependency points). Re-running it moves an existing checkout to that revision.
set -e
REV=d4db25090b88cb3ab7d48faefbe3c992e5f80fc7
root=$(cd "$(dirname "$0")/../../.." && pwd)
dir=$root/build/yakogl
if [ ! -d "$dir/.git" ]; then
	mkdir -p "$root/build"
	git clone -q --no-checkout https://github.com/signal-slot/yakogl "$dir"
fi
git -C "$dir" cat-file -e "$REV^{commit}" 2>/dev/null || git -C "$dir" fetch -q origin
git -C "$dir" -c advice.detachedHead=false checkout -q "$REV"
echo "yakogl $REV in $dir"
