#!/usr/bin/env bash
# scripts/emit-c-inline.rb: two units from nfcxx --emit-c that instantiate the same template link and run after it, the
# symbol stays weak, and gcc inlines it. Linux (ELF) only.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd -P)
[ "$(uname -s)" = Linux ] || { echo "skip: ELF only"; exit 0; }
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cd "$tmp" || exit 1
cat >get.h <<'EOF'
template <class T> struct Row {
    T v[8];
    T &at(int i) { return v[i]; }
};
EOF
cat >one.cpp <<'EOF'
#include "get.h"
extern "C" int sum(Row<int> *r) {
    int s = 0;
    for (int i = 0; i < 8; i++) s += r->at(i);
    return s;
}
EOF
cat >two.cpp <<'EOF'
#include "get.h"
extern "C" int sum(Row<int> *r);
int main() {
    Row<int> r;
    for (int i = 0; i < 8; i++) r.at(i) = i;
    return sum(&r) == 28 ? 0 : 1;
}
EOF
fail() { echo "FAIL: $1"; exit 1; }
for u in one two; do
  "$root/nfcxx" --freestanding --emit-c "$u.cpp" >"$u.raw.c" || fail "--emit-c $u"
  ruby "$root/scripts/emit-c-inline.rb" "$u.raw.c" >"$u.c" || fail "emit-c-inline $u"
  gcc -O2 -w -fno-ipa-ra -c "$u.c" -o "$u.o" || fail "compiling $u"
done
gcc one.o two.o -o prog || fail "linking the two units"
./prog || fail "wrong result"
nm one.o | grep -q ' W .*Row.*at' || fail "the member is no longer weak"
! objdump -dr --no-show-raw-insn one.o | sed -n '/<sum>:/,/^$/p' | grep -q 'Row' || fail "sum still calls the member"
echo "ok: emit-c-inline"
