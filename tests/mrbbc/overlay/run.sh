#!/usr/bin/env bash
# scripts/world-overlay.sh: the pinned tree with the overlay applied, the upstream's uncommitted edits left out, and a
# patch that does not apply (or a pin that is missing) failing the build. Run: tests/mrbbc/overlay/run.sh
set -u
root=$(cd "$(dirname "$0")/../../.." && pwd)
script=$root/scripts/world-overlay.sh
work=$(mktemp -d "${TMPDIR:-/tmp}/world-overlay.XXXXXX")
trap 'rm -rf "$work"' EXIT
fail=0
check() { if [ "$2" = "$3" ]; then echo "ok: $1"; else echo "FAIL: $1 (got '$2', want '$3')"; fail=1; fi; }

up=$work/upstream
mkdir -p "$up/lib"
git -C "$up" init -q
printf 'one\n' > "$up/a.txt"
printf 'keep\n' > "$up/lib/b.txt"
git -C "$up" add . && git -C "$up" -c user.name=t -c user.email=t@t commit -q -m pinned
pin=$(git -C "$up" rev-parse HEAD)
printf 'uncommitted\n' > "$up/a.txt"   # an edit in the checkout: must not reach the world

world=$work/world
mkdir -p "$world/overlay"
echo "$pin" > "$world/PIN"
cat > "$world/overlay/0001-a.patch" <<'PATCH'
--- a/a.txt
+++ b/a.txt
@@ -1 +1 @@
-one
+uno
PATCH

out=$work/out
"$script" "$up" "$world" "$out" > "$work/log" 2>&1; status=$?
check "overlay builds" "$status" "0"
check "patched file" "$(cat "$out/a.txt")" "uno"
check "other file kept" "$(cat "$out/lib/b.txt")" "keep"
check "uncommitted edit left out" "$(grep -c uncommitted "$out/a.txt")" "0"
check "upstream checkout only read" "$(cat "$up/a.txt")" "uncommitted"

printf 'no such line\n' > "$world/overlay/0002-bad.patch"
"$script" "$up" "$world" "$work/out2" > "$work/log2" 2>&1; status=$?
check "a patch that does not apply fails" "$status" "1"

rm "$world/overlay/0002-bad.patch"
echo 0000000000000000000000000000000000000000 > "$world/PIN"
"$script" "$up" "$world" "$work/out3" > "$work/log3" 2>&1; status=$?
check "a missing pin fails" "$status" "1"

ruby "$root/tests/mrbbc/overlay/anonymous_cache.rb" || fail=1

[ "$fail" -eq 0 ] && echo "world-overlay: all checks passed"
exit "$fail"
