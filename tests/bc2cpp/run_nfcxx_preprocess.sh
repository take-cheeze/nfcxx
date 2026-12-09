#!/usr/bin/env bash
# Native world of the -E planner: the compiled helper nfcxx-preprocess (scripts/nfcxx-preprocess.rb with its entry
# scripts/nfcxx-preprocess-main.rb, scripts/nfcxx-mrbbc.rb) against `ruby scripts/nfcxx-preprocess.rb`: the records on stdin
# (every kind, the defaults, repeated scalars, empty values and records, "=" in values, newlines and non-UTF-8 bytes, a long
# list) and an unknown record kind. tests/bc2cpp/mrbbc_planner_world.rb runs the cases.
set -euo pipefail
cd "$(dirname "$0")/../.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
ruby_bin=${BC2CPP_RUBY:-ruby}
"$ruby_bin" - > "$work/cases" <<'RUBY'
require 'json'
recs = ->(list) { list.map { |r| r.b + "\0".b }.join }
inputs = [
  '', "\0", "\0\0", recs.(%w[shost=g++ sstd=--c++17 rA.cpp]),
  recs.(['shost=/usr/bin/c++', 'sstd=--c++20', 'sxlang=c++', 'eD1=1', 'e-UX', 'c-O2', 'c-Wall', 'd/sys/one', 'd/sys two',
         'ipre.h', 'iother.h', 'ra.cpp', 'rb.cpp', 'sstdin_src=1', 'soutset=1', 'sout=a.ii']),
  recs.(%w[soutset=1 sout= sstdin_src=0 sxlang=]), recs.(%w[soutset=0 sout=x.ii sstdin_src=2]),
  recs.(%w[shost=a shost=b sstd=--c++11 sstd=c++14 s=noname snoequals s]),
  recs.(['e', 'c', 'd', 'i', 'r', "rline\nbreak.cpp", "rcaf\xc3\xa9.cpp".b, "d\xff\xfe".b, 'sout=a=b', 'soutset=1']),
  recs.(['rA.cpp']) + 'rtail-without-nul',
  recs.(Array.new(500) { |i| "c-DV#{i}=#{i}" } + Array.new(200) { |i| "rs#{i}.cpp" }),
  recs.(%w[rA.cpp qbad rB.cpp]), recs.(['x']), recs.(["\xffbad".b]), recs.(["\xc3\xa9bad".b]), recs.(["\nbad"]),
  "rA.cpp\0\0rB.cpp\0"
]
inputs.each do |input|
  puts JSON.generate('args' => [], 'stdin' => [input].pack('m0'))
  puts JSON.generate('args' => [], 'stdin' => [input].pack('m0'), 'env' => { 'LANG' => 'C.UTF-8' })
end
puts JSON.generate('args' => [['ignored'].pack('m0')], 'stdin' => [recs.(%w[rA.cpp])].pack('m0'))
RUBY
# compiles scripts/nfcxx-preprocess.rb and scripts/nfcxx-preprocess-main.rb
"$ruby_bin" tests/bc2cpp/mrbbc_planner_world.rb nfcxx-preprocess "$work/cases" 8
echo 'PASS mrbbc nfcxx_preprocess'
