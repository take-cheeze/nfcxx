#!/usr/bin/env bash
# Class layout dumps (-fdump-record-layouts, -fdump-lang-class=, /d1reportSingleClassLayout<C>; docs/notes/layout-dump.md).
# The offsets and sizes the dump prints are checked against the host compiler's own offsetof / sizeof / alignof for the
# same classes (classes.cpp, classes_c.c; built with -DLAYOUT_CHECK). Needs the layout front end: scripts/setup-layout-edg.sh.
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
here=$root/tests/layout
work=$(mktemp -d "${TMPDIR:-/tmp}/nfcxx-layout.XXXXXX")
trap 'rm -rf "$work"' EXIT
fail=0

# compare REFERENCE DUMP LABEL: every offset and size in the dump is the host compiler's; at least 10 values are checked, so an empty comparison fails.
compare() {
  ruby -e '
    ref = {}
    File.foreach(ARGV[0]) do |l|
      if l =~ /\A(\S+) sizeof (\d+) align (\d+)/ then ref["#{$1} sizeof"] = $2; ref["#{$1} align"] = $3
      elsif l =~ /\A(\S+?)\.(\w+) (\d+)/ then ref["#{$1}.#{$2}"] = $3
      end
    end
    cls = nil; checked = 0; bad = []
    File.foreach(ARGV[1]) do |l|
      if l =~ /\A\*\*\* Layout of \S+ (\S+)/ then cls = $1
      elsif l =~ /\A\s+(\d+) \| (?:\S.*? )?(\w+)\s*\z/ && cls then
        key = "#{cls}.#{$2}"
        next unless ref.key?(key)
        checked += 1
        bad << "#{key}: dump #{$1} host #{ref[key]}" unless ref[key] == $1
      elsif l =~ /\A\s+\| \[sizeof=(\d+), align=(\d+),/ && cls then
        { "sizeof" => $1, "align" => $2 }.each do |k, v|
          checked += 1
          bad << "#{cls} #{k}: dump #{v} host #{ref["#{cls} #{k}"]}" unless ref["#{cls} #{k}"] == v
        end
      end
    end
    puts "#{ARGV[2]}: checked #{checked} values"
    bad.each { |b| puts "MISMATCH #{b}" }
    exit(checked >= 10 && bad.empty? ? 0 : 1)
  ' "$1" "$2" "$3"
}

for src in classes.cpp classes_c.c; do
  name=${src%.*}
  if [ "${src##*.}" = c ]; then cc=gcc; else cc=g++; fi
  "$cc" -DLAYOUT_CHECK -w -o "$work/$name.check" "$here/$src"
  "$work/$name.check" > "$work/$name.reference.txt"
  "$root/scripts/nfcxx-layout-dump.rb" -fdump-record-layouts -fdump-vtable-layouts "$here/$src" > "$work/$name.dump.txt"
  "$root/nfcxx" --backend=gcc -fdump-record-layouts "$here/$src" -o "$work/$name" > "$work/$name.driver.txt"
  "$work/$name"
  grep -q '\*\*\* Layout of' "$work/$name.driver.txt" || { echo "FAIL: driver did not print the dump of $src"; fail=1; }
  compare "$work/$name.reference.txt" "$work/$name.dump.txt" "$src" || fail=1
done

# The other spellings: gcc's file, and the MSVC single-class report.
"$root/nfcxx" --backend=gcc -fdump-lang-class="$work/lang.class" "$here/classes.cpp" -o "$work/lang" >/dev/null
grep -q '\*\*\* Layout of struct X' "$work/lang.class" || { echo "FAIL: -fdump-lang-class=FILE"; fail=1; }
"$root/nfcxx" --backend=gcc '/d1reportSingleClassLayoutU' "$here/classes.cpp" -o "$work/msvc" > "$work/msvc.txt"
if grep -q 'Layout of struct U' "$work/msvc.txt" && ! grep -q 'Layout of struct X' "$work/msvc.txt"; then :; else echo "FAIL: /d1reportSingleClassLayout<C>"; fail=1; fi

[ "$fail" = 0 ] && echo "layout: OK" || { echo "layout: FAILED"; exit 1; }
