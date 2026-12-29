#!/usr/bin/env bash
# --compress-debug-sections (scripts/nfld-deflate.rb, docs/notes/nfld.md): what binutils inflates is what the link without it
# writes.   bash tests/nfld/compress.sh (run.sh runs it)
set -u
here=$(cd "$(dirname "$0")" && pwd -P); repo=$(cd "$here/../.." && pwd -P)
case "$(uname -sm)" in "Linux x86_64" | "Linux aarch64") ;; *) echo "nfld: skipped (Linux x86-64 and arm64 only)"; exit 0 ;; esac
. "$here/lib.sh"
z=-Wl,--compress-debug-sections=zlib

# inflated FILE PLAIN NAME: FILE's debug sections, inflated, are PLAIN's, and the rest of its sections too (but the build ID,
# which covers the output as it is written)
inflated() {
  objcopy --decompress-debug-sections "$1" un 2> err || { bad "$3: objcopy"; head -3 err; return; }
  local s differ=""
  for s in $(readelf -SW "$2" | sed -n 's/^ *\[ *[0-9]*\] \(\.[^ ]*\) .*/\1/p' | grep -v '^\.shstrtab$\|\.bss\|^\.note\.gnu\.build-id$'); do
    objcopy -O binary --only-section="$s" --set-section-flags "$s"=alloc "$2" a.bin 2> /dev/null
    objcopy -O binary --only-section="$s" --set-section-flags "$s"=alloc un b.bin 2> /dev/null
    cmp -s a.bin b.bin || differ="$differ $s"
  done
  if [ -z "$differ" ]; then ok; else bad "$3: differs in$differ"; fi
}

printf '#include <iostream>\n#include <map>\n#include <regex>\n#include <string>\nint main() { std::map<std::string, int> m; m["a"] = 1; std::cout << m.size() << std::regex_match("aaa", std::regex("a+")) << "\\n"; }\n' > t.cpp
g++ -g -O1 -c t.cpp || bad "compile"
g++ "${nfld[@]}" -o plain t.o && g++ "${nfld[@]}" -o packed t.o $z || bad "link"
says "it runs" "11" ./packed
says "the sections are marked compressed" "yes" sh -c "readelf -SW packed | grep -q '\.debug_info .* C ' && echo yes"
says "readelf's warnings" "" sh -c 'readelf -aW --debug-dump=info packed 2>&1 > /dev/null | head -3'
[ "$(stat -c%s packed)" -lt $(($(stat -c%s plain) * 6 / 10)) ] && ok || bad "not much smaller"
# a section of more than one shard
echo 'const char big[] __attribute__((used, section(".debug_nfld_big"))) = { [0 ... 3000000] = 7, 1, 2, 3 };' > big.c && gcc -c -w big.c &&
  g++ "${nfld[@]}" -o plain t.o big.o && g++ "${nfld[@]}" -o packed t.o big.o $z || bad "link a large section"
inflated packed plain "zlib"
g++ "${nfld[@]}" -o one t.o big.o $z -Wl,--threads=1 && cmp -s one packed && ok || bad "one process writes other bytes"
g++ "${nfld[@]}" -o gabi t.o big.o -Wl,--compress-debug-sections,zlib-gabi && cmp -s gabi packed && ok || bad "zlib-gabi"
g++ "${nfld[@]}" -o none t.o big.o $z -Wl,--compress-debug-sections=none && cmp -s none plain && ok || bad "=none"
# zstd: a frame per shard
zs=-Wl,--compress-debug-sections=zstd
g++ "${nfld[@]}" -o zpacked t.o big.o $zs || bad "link with zstd"
says "it runs" "11" ./zpacked
# binutils reads zstd sections from 2.40 (Ubuntu 22.04's is older)
if objcopy --help 2>&1 | grep -q zstd; then reads_zstd=1; else reads_zstd=""; fi
if [ -n "$reads_zstd" ]; then
  says "readelf's warnings" "" sh -c 'readelf -aW --debug-dump=info zpacked 2>&1 > /dev/null | head -3'
  says "the sections are zstd ones" "yes" sh -c "readelf -SW --section-details zpacked | grep -q ZSTD && echo yes"
  inflated zpacked plain "zstd"
fi
[ "$(stat -c%s zpacked)" -lt $(($(stat -c%s packed) * 11 / 10)) ] && ok || bad "zstd: much larger than zlib"
g++ "${nfld[@]}" -o zone t.o big.o $zs -Wl,--threads=1 && cmp -s zone zpacked && ok || bad "zstd: one process writes other bytes"
# without the system's libraries nfld compresses by itself
NFLD_BUILTIN_CODEC=1 g++ "${nfld[@]}" -o own t.o big.o $z && ! cmp -s own packed && ok || bad "own zlib: not used"
inflated own plain "own zlib"
NFLD_BUILTIN_CODEC=1 g++ "${nfld[@]}" -o zown t.o big.o $zs || bad "own zstd: link"
[ -z "$reads_zstd" ] || inflated zown plain "own zstd"
NFLD_BUILTIN_CODEC=1 same_bytes t.o big.o $z
NFLD_BUILTIN_CODEC=1 same_bytes t.o big.o $zs
says "a BufError of Zlib's" "ok" ruby "$here/codec_retry.rb"
# a large section that compression does not shrink stays as it is, among ones that do
head -c 200000 /dev/urandom > noise && printf '.section .debug_nfld_noise,""\n.incbin "noise"\n' > noise.s && gcc -c noise.s &&
  g++ "${nfld[@]}" -o plain t.o noise.o && g++ "${nfld[@]}" -o packed t.o noise.o $z || bad "link noise"
says "noise is left as it is" "yes" sh -c "readelf -SW packed | grep '\.debug_nfld_noise' | grep -qv ' C ' && readelf -SW packed | grep -q '\.debug_info .* C ' && echo yes"
inflated packed plain "noise"
same_bytes t.o noise.o $z
# -r, and a link of what it gives
g++ -g -c -o u.o -x c++ - <<< 'int f() { return 3; }'; g++ -g -c -o v.o -x c++ - <<< 'int f(); int main() { return f() - 3; }'
ruby "$repo/scripts/nfld.rb" -r -o r.o u.o v.o --compress-debug-sections=zlib && g++ -g "${nfld[@]}" -o from_r r.o && ./from_r && ok || bad "-r with --compress-debug-sections"
same_bytes t.o big.o $z
same_bytes t.o big.o $zs
echo "nfld compressed debug sections: $pass passed, $fail failed"
[ "$fail" = 0 ]
