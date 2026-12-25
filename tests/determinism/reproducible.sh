#!/usr/bin/env bash
# Reproducible output (docs/notes/reproducible.md), on Path B and the gcc backend:
#   - __FILE__ and its kin, in the source and in headers, are the names g++ gives; -ffile-prefix-map and -fmacro-prefix-map apply;
#     __DATE__ and __TIME__ are SOURCE_DATE_EPOCH's, and a bad SOURCE_DATE_EPOCH is an error;
#   - the same program in two directories gives the same object, with -g too, and the directory's name is not in it;
#   - NFCXX_PATHB_FALLBACK=none: a program that Path B does not build is an error;
#   - a tree that cannot be written, at another path (a read-only bind mount; skipped where user namespaces are not allowed).
root=$(cd "$(dirname "$0")/../.." && pwd)
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
unset NFCXX_BACKEND NFCXX_PATHB_FALLBACK
export root tmp SOURCE_DATE_EPOCH=86400
for d in a b; do
  mkdir -p "$tmp/$d/src/inc" "$tmp/$d/lib"
  cat > "$tmp/$d/src/f.cpp" <<'CPP'
#include <cstdio>
#include <source_location>
#include <vector>
#include "inc/h.h"
#include "../lib/l.h"
#include <l2.h>
inline const char *where(const char *f = __builtin_FILE()) { return f; }
int main() {
  std::vector<int> v(3);
  puts(__FILE__); puts(__BASE_FILE__); puts(H); puts(h()); puts(l()); puts(l2()); puts(where());
  puts(std::source_location::current().file_name());
  puts(__DATE__ " " __TIME__);
#line 7 "gen.y"
  puts(__FILE__);
  return v[1];
}
CPP
  printf '#define H __FILE__\ninline const char *h() { return __FILE__; }\n' > "$tmp/$d/src/inc/h.h"
  printf 'inline const char *l() { return __FILE__; }\n' > "$tmp/$d/lib/l.h"
  printf 'inline const char *l2() { return __FILE__; }\n' > "$tmp/$d/lib/l2.h"
  printf '#include <stdio.h>\nint main(void) { puts(__FILE__); puts(__DATE__ " " __TIME__); return 0; }\n' > "$tmp/$d/src/c.c"
done
printf 'int main() { return __builtin_nfcxx_no_such(); }\n' > "$tmp/bad.cpp"   # no compiler takes it

check() { if [ "$2" = "$3" ]; then echo "ok   $1"; else echo "FAIL $1"; diff <(echo "$2") <(echo "$3") | head -20; fi; }
names() {  # names NAME DRIVER...: the program prints what the reference compiler's prints
  local name=$1 id ref src=src/f.cpp; shift
  id=$(echo "$name" | tr -c 'a-z0-9\n' _); ref="g++ -std=c++23"
  case $name in *.c) src=src/c.c; ref=gcc ;; esac
  cd "$tmp/a" || return
  for map in "" "-ffile-prefix-map=src=SRC" "-fmacro-prefix-map=lib/=" ; do
    $ref -Ilib $map $src -o "../$id.ref" && "$@" -Ilib $map $src -o "../$id.out" 2> "../$id.err"
    check "names, $name $map" "$("../$id.ref")" "$("../$id.out")"
    check "messages, $name $map" "" "$(cat "../$id.err")"
  done
}
folders() {  # folders NAME DRIVER...: the same object from both directories
  local name=$1 id d; shift
  id=$(echo "$name" | tr -c 'a-z0-9\n' _)
  for d in a b; do (cd "$tmp/$d" && "$@" -Ilib "-ffile-prefix-map=$PWD=." -c "$PWD/src/f.cpp" -o "$tmp/$id.$d.o") || echo "FAIL compile, $name"; done
  if cmp "$tmp/$id.a.o" "$tmp/$id.b.o" && ! grep -aq "$tmp" "$tmp/$id.a.o"; then echo "ok   folders, $name"; else echo "FAIL folders, $name"; fi
  case $name in *-g*) if readelf -SW "$tmp/$id.a.o" | grep -q '\.debug_line'; then echo "ok   debug lines, $name"; else echo "FAIL debug lines, $name"; fi ;; esac
}
variable() {  # NFCXX_PREFIX_MAP: maps for every command (nix/hook.sh); an option of the command line comes after them
  local driver out
  for driver in nfcxx nfcc; do
    out=$(cd "$tmp/a" && export NFCXX_PREFIX_MAP=$'-fmacro-prefix-map=src=ONE\n-fmacro-prefix-map=lib=L\n' &&
      "$root/$driver" src/c.c -o "../v.$driver" && "../v.$driver" && "$root/$driver" -ffile-prefix-map=src/=TWO/ src/c.c -o "../v.$driver" && "../v.$driver")
    check "NFCXX_PREFIX_MAP, $driver" $'ONE/c.c\nJan  2 1970 00:00:00\nTWO/c.c\nJan  2 1970 00:00:00' "$out"
  done
}
refusals() {
  local out
  out=$(cd "$tmp/a" && SOURCE_DATE_EPOCH=soon "$root/nfcxx" --backend=pathb -c src/c.c -o ../e.o 2>&1) && echo "FAIL SOURCE_DATE_EPOCH=soon was taken"
  case $out in *"SOURCE_DATE_EPOCH must expand"*) echo "ok   SOURCE_DATE_EPOCH=soon is refused" ;; *) echo "FAIL SOURCE_DATE_EPOCH=soon: $out" ;; esac
  out=$(NFCXX_PATHB_FALLBACK=none "$root/nfcxx" -c "$tmp/bad.cpp" -o "$tmp/bad.o" 2>&1) && echo "FAIL a bad program was built"
  case $out in *"with the gcc backend"*) echo "FAIL NFCXX_PATHB_FALLBACK=none: $out" ;; *) echo "ok   NFCXX_PATHB_FALLBACK=none has no fallback" ;; esac
}
read_only() {
  mkdir -p "$tmp/tree" "$tmp/t"
  if ! unshare -rm true 2> "$tmp/unshare"; then echo "skip a read-only tree: $(cat "$tmp/unshare")"; return; fi
  unshare -rm bash -c '
    # (a user namespace keeps the flags the mount has: a remount must name them)
    flags=$(findmnt -no OPTIONS -T "$root" | tr , "\n" | grep -xE "nosuid|nodev|noexec|noatime|nodiratime|relatime" | tr "\n" ,)
    mount --bind "$root" "$tmp/tree" && mount -o "remount,bind,${flags}ro" "$tmp/tree" || { echo "skip a read-only tree: no bind mount"; exit; }
    touch "$tmp/tree/build/x" 2>> "$tmp/unshare" && { echo "FAIL the tree can be written"; exit; }
    export TMPDIR="$tmp/t" HOME="$tmp/no-home" NFCXX_PATHB_FALLBACK=none
    cd "$tmp/a" || exit
    want=$(printf "src/c.c\nJan  2 1970 00:00:00")
    for c in "nfcxx src/f.cpp" "nfcxx src/c.c" "nfcc src/c.c"; do
      if "$tmp/tree/"$c -Ilib -o ../ro && ../ro > ../ro.out; then echo "ok   read-only tree, $c"; else echo "FAIL read-only tree, $c"; fi
    done
    [ "$(cat ../ro.out)" = "$want" ] || echo "FAIL read-only tree: $(cat ../ro.out)"
    if [ -e "$HOME" ]; then echo "FAIL a missing HOME was made"; else echo "ok   a missing HOME is left alone"; fi
  '
}
export -f check names folders variable refusals read_only
printf '%s\n' 'names pathb "$root/nfcxx" -std=c++23' 'names gcc "$root/nfcxx" --backend=gcc -std=c++23' 'names nfcc.c "$root/nfcc"' \
  'names pathb.c "$root/nfcxx"' 'folders pathb "$root/nfcxx"' 'folders "pathb -g" "$root/nfcxx" -g' 'folders "pathb -g -flto" "$root/nfcxx" -g -flto' \
  'folders gcc "$root/nfcxx" --backend=gcc' 'folders "gcc -g" "$root/nfcxx" --backend=gcc -g' variable refusals read_only |
  xargs -d '\n' -P "${JOBS:-3}" -I{} bash -c '{ {}; } > "$(mktemp "$tmp/log.XXXXXX")" 2>&1'
cat "$tmp"/log.* | tee "$tmp/all"
echo "reproducible: $(grep -c '^ok' "$tmp/all") ok, $(grep -c '^FAIL' "$tmp/all") failed"
! grep -v '^ok \|^skip ' "$tmp/all" | grep -q .
