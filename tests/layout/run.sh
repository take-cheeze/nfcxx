#!/usr/bin/env bash
# Class layout dumps (-fdump-record-layouts, -fdump-lang-class=, /d1reportSingleClassLayout<C>; docs/notes/layout-dump.md).
# The offsets and sizes the dump prints are checked against the host compiler's own offsetof / sizeof / alignof for the
# same classes (tests/layout/classes.cpp, built with -DLAYOUT_CHECK). Needs the layout front end: scripts/setup-layout-edg.sh.
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
here=$root/tests/layout
work=$(mktemp -d "${TMPDIR:-/tmp}/nfcxx-layout.XXXXXX")
trap 'rm -rf "$work"' EXIT
fail=0

# 1. The host compiler's numbers: "Name sizeof S align A" and "Name.member OFFSET".
g++ -DLAYOUT_CHECK -w -o "$work/check" "$here/classes.cpp"
"$work/check" > "$work/reference.txt"

# 2. The dump (stdout of the Ruby tool), then the same dump through the driver with the program built and run.
"$root/scripts/nfcxx-layout-dump.rb" -fdump-record-layouts -fdump-vtable-layouts "$here/classes.cpp" > "$work/dump.txt"
"$root/nfcxx" --backend=gcc -fdump-record-layouts "$here/classes.cpp" -o "$work/classes" > "$work/driver.txt"
"$work/classes"
grep -q '\*\*\* Layout of struct D' "$work/driver.txt" || { echo "FAIL: driver did not print the dump"; fail=1; }

# 3. Compare: every offset and size in the dump is the host compiler's.
ruby -e '
  ref = {}
  File.foreach(ARGV[0]) do |l|
    if l =~ /\A(\w+) sizeof (\d+) align (\d+)/ then ref["#{$1} sizeof"] = $2; ref["#{$1} align"] = $3
    elsif l =~ /\A(\w+)\.(\w+) (\d+)/ then ref["#{$1}.#{$2}"] = $3
    end
  end
  cls = nil; checked = 0; bad = []
  File.foreach(ARGV[1]) do |l|
    if l =~ /\A\*\*\* Layout of \w+ (\w+)/ then cls = $1
    elsif l =~ /\A\s+(\d+) \| (?:\S.*? )?(\w+)\s*\z/ && cls then
      key = "#{cls}.#{$2}"
      next unless ref.key?(key)
      checked += 1
      bad << "#{key}: dump #{$1} host #{ref[key]}" unless ref[key] == $1
    elsif l =~ /\A\s+\| \[sizeof=(\d+), align=(\d+)\]/ && cls then
      %w[sizeof align].zip([$1, $2]).each do |k, v|
        checked += 1
        bad << "#{cls} #{k}: dump #{v} host #{ref["#{cls} #{k}"]}" unless ref["#{cls} #{k}"] == v
      end
    end
  end
  puts "checked #{checked} values"
  bad.each { |b| puts "MISMATCH #{b}" }
  exit(checked >= 20 && bad.empty? ? 0 : 1)
' "$work/reference.txt" "$work/dump.txt" || fail=1

# 4. The other spellings: gcc'"'"'s file (stdout and a name) and the MSVC single-class report.
"$root/nfcxx" --backend=gcc -fdump-lang-class="$work/lang.class" "$here/classes.cpp" -o "$work/lang" >/dev/null
grep -q '\*\*\* Layout of struct X' "$work/lang.class" || { echo "FAIL: -fdump-lang-class=FILE"; fail=1; }
"$root/nfcxx" --backend=gcc '/d1reportSingleClassLayoutU' "$here/classes.cpp" -o "$work/msvc" > "$work/msvc.txt"
if grep -q 'Layout of struct U' "$work/msvc.txt" && ! grep -q 'Layout of struct X' "$work/msvc.txt"; then :; else echo "FAIL: /d1reportSingleClassLayout<C>"; fail=1; fi

[ "$fail" = 0 ] && echo "layout: OK" || { echo "layout: FAILED"; exit 1; }
