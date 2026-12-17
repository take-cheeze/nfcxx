#!/usr/bin/env bash
# Run after scripts/setup-mrustc.sh on a host with perf instruction counters.
set -euo pipefail
cd "$(dirname "$0")/../../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# COMPARE_RUSTC=1 also measures the installed rustc, using the same
# edition, inputs, optimization flag and output check.
count() {
    local binary=$1 expected=$2
    echo "${binary##*/}"
    perf stat -r 3 -e instructions:u "$binary" > "$tmp/out"
    printf '%s\n' "$expected" "$expected" "$expected" | diff -u - "$tmp/out"
}

measure() {
    local name=$1 expected=$2
    scripts/mrustc-monomir.sh "tests/mrustc/bench/$name.rs" -o "$tmp/$name" -O
    count "$tmp/$name" "$expected"
    if [[ ${COMPARE_RUSTC:-0} == 1 ]]; then
        rustc --edition 2021 -O "tests/mrustc/bench/$name.rs" -o "$tmp/$name.rustc"
        count "$tmp/$name.rustc" "$expected"
    fi
}

measure hash 'hash 100000 19024680'
measure sum 999990000000
measure format 4888890
measure array 50000010000000
measure vec 1999999000000
