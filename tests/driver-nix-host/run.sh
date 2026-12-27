#!/usr/bin/env bash
# The Nix package nfcxxHost leaves out the files of nix/other-targets.json. This compiles for the host with a tree that does not have them, so
# that a use of one is noticed without Nix.
cd "$(dirname "$0")/../.." || exit 1
root=$PWD
[ -x build/pathb/cmake/bin/cpfe ] && [ -x build/edg/bin/cpfe ] || { echo "skip: the front ends are not built"; exit 0; }
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
mkdir "$tmp/tree" "$tmp/tree/build"
ruby -rjson -rfileutils -e '
  other = JSON.parse(File.read("nix/other-targets.json"))
  names = other["scripts"].map { |p| /\A(?:#{p})\z/ }
  tree = ARGV[0]
  FileUtils.cp(%w[nfcxx nfcc], tree)
  %w[be 3rd].each { |d| File.symlink("#{Dir.pwd}/#{d}", "#{tree}/#{d}") }
  %w[scripts lib].each { |d| Dir.mkdir("#{tree}/#{d}") }
  Dir.children("scripts").each { |f| FileUtils.cp_r("scripts/#{f}", "#{tree}/scripts/", preserve: true) if names.none? { |p| p.match?(f) } }
  FileUtils.cp("nix/no-helpers.rb", "#{tree}/scripts/nfcxx-mrbbc.rb")
  (Dir.children("lib") - other["lib"]).each { |d| FileUtils.cp_r("lib/#{d}", "#{tree}/lib/", preserve: true) }
  Dir.mkdir("#{tree}/tools")
  (Dir.children("tools") - other["tools"]).each { |d| File.symlink("#{Dir.pwd}/tools/#{d}", "#{tree}/tools/#{d}") }
  gone = other["lib"].reject { |d| File.directory?("lib/#{d}") }
  abort "FAIL nix/other-targets.json: no lib/#{gone.join(", lib/")}" unless gone.empty?
' "$tmp/tree" || exit 1
for d in build/*; do [ "$d" = build/cuda-rewrite ] || ln -s "$root/$d" "$tmp/tree/build/"; done
cd "$tmp" || exit 1
printf '#include <vector>\n#include <cstdio>\nint main() { std::vector<int> v{1, 2}; try { (void)v.at(2); } catch (...) { puts("caught"); } }\n' > t.cpp
printf '#include <stdio.h>\nint main(void) { puts("caught"); return 0; }\n' > t.c
# try DRIVER ARGS...: compile, link and run (the Ruby of the scripts, as in the package)
export NFCXX_PATHB_FALLBACK=none NFCXX_MRB_BACKEND=ruby
try() {
  local out=$tmp/$(tr -c 'a-z0-9\n' _ <<<"$*") got
  if got=$("$tmp/tree/$1" "${@:2}" -o "$out" 2>&1 && "$out" 2>&1) && [ "${got##*$'\n'}" = caught ]; then echo "ok   $*"
  else echo "FAIL $* (does it use a file of nix/other-targets.json?)"; tail -5 <<<"$got"; : > "$tmp/failed"; fi
}
n=0
run() { try "$@" & n=$((n + 1)); [ $((n % 3)) != 0 ] || wait; }
run nfcxx -O2 t.cpp
run nfcxx -O0 -g t.cpp
run nfcxx -O2 -flto t.cpp
run nfcxx --backend=gcc t.cpp
run nfcxx -fsanitize=address,undefined t.cpp
run nfcxx -fopenmp -pthread t.cpp
run nfcxx -std=c++20 -static t.cpp
run nfcc -O2 t.c
wait
[ ! -e "$tmp/failed" ]
