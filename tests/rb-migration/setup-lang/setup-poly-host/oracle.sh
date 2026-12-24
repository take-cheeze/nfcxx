#!/usr/bin/env bash
# Build the Lua that lib/poly embeds with the HOST compilers (gcc and g++), for machines where nfcxx itself is not built
# (tests/uop/run_poly.sh with UOP_HOST=1): the same version and settings as scripts/setup-poly-lua.sh (ldo.c as C++),
# without nfcc or nfcxx and without any patch. JavaScript (nfcast-js, lib/ast/js) is built from source with the program. Ruby (nfcast-rb) is scripts/setup-poly-rb.sh and Go (yaegi) scripts/setup-poly-go.sh,
# which already use the host's compilers, and Python is the system CPython; none of them is built here.
#   scripts/setup-poly-host.sh lua             builds build/poly-host/<language>/{lib,include}
#   FORCE=1                                    rebuild even if the library exists
# Exit status: 0 built (or up to date); 3 cannot be built here (a tool or a download is missing); 1 the build failed.
# Sources, at the pins of the other setup scripts: Lua 5.4.9 as the source tarball of the Ubuntu archive (checked against the
# sha256 below; the upstream tag tarball of GitHub is tried first). Needs curl, tar, gcc, g++, ar.
cd "$(dirname "$0")/.."
root=$PWD; work=$root/build/poly-host
lang=${1:-}
skip() { echo "setup-poly-host: $*" >&2; exit 3; }
case $lang in lua) ;; *) echo "usage: $0 lua" >&2; exit 1 ;; esac
for t in curl tar gcc g++ ar; do command -v $t >/dev/null || skip "$t not found"; done
dest=$work/$lang
[ -z "${FORCE:-}" ] && [ -f "$dest/.built" ] && exit 0
mkdir -p "$work"; exec 9>"$work/.lock"; command -v flock >/dev/null && flock 9 || true
[ -z "${FORCE:-}" ] && [ -f "$dest/.built" ] && exit 0
log=$work/build-$lang.log; : > "$log"
fail() { tail -20 "$log" >&2; echo "setup-poly-host: $lang build failed (log: $log)" >&2; exit 1; }

# fetch OUT SHA256 URL...: the first URL that downloads; a download from the Ubuntu archive must match SHA256
fetch() {
  local out=$1 sha=$2 u; shift 2
  for u in "$@"; do
    curl -sSfL -m 120 -o "$out" "$u" 2>>"$log" || continue
    case $u in *archive.ubuntu.com*) [ "$(sha256sum "$out" | cut -d' ' -f1)" = "$sha" ] || { echo "checksum mismatch: $u" >>"$log"; continue; } ;; esac
    return 0
  done
  return 1
}

case $lang in
lua)
  src=$work/lua-src; rm -rf "$src"; mkdir -p "$src"
  fetch "$work/lua.tgz" 2335b6c582a52654f94612bf10d2f4672805d05329aa6568b1d8cd9e5c6fb8e6 \
    "https://github.com/lua/lua/archive/312b9efaa1061c2c4cad08554dbc1351c3270eef.tar.gz" \
    "http://archive.ubuntu.com/ubuntu/pool/main/l/lua5.4/lua5.4_5.4.9.orig.tar.gz" || skip "cannot download Lua 5.4.9"
  tar xzf "$work/lua.tgz" -C "$src" --strip-components=1 || fail
  [ -d "$src/src" ] && src=$src/src
  out=$work/lua-out; rm -rf "$out"; mkdir -p "$out"
  # ldo.c is the one file that raises errors (longjmp, or throw when compiled as C++): it is built as C++, the others as C
  printf 'extern "C" {\n#include "%s/ldo.c"\n}\n' "$src" > "$out/ldo-cxx.cpp"
  for f in "$src"/l*.c; do
    b=$(basename "$f" .c)
    case $b in lua|luac|ltests|onelua|linit|liolib|loslib|loadlib|ldblib) continue ;; esac
    if [ "$b" = ldo ]; then g++ -c -O2 -I"$src" "$out/ldo-cxx.cpp" -o "$out/ldo.o" >>"$log" 2>&1 || fail
    else gcc -c -O2 -I"$src" "$f" -o "$out/$b.o" >>"$log" 2>&1 || fail; fi
  done
  rm -rf "$dest"; mkdir -p "$dest/lib" "$dest/include"
  ar rcs "$dest/lib/liblua.a" "$out"/*.o && cp "$src/lua.h" "$src/luaconf.h" "$src/lauxlib.h" "$src/lualib.h" "$dest/include/" || fail
  ;;
esac
touch "$dest/.built"
echo "setup-poly-host: built $dest" >&2
