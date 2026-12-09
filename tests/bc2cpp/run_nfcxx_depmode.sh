#!/usr/bin/env bash
# Native world of the dependency-file planner: the compiled helper nfcxx-depmode (scripts/nfcxx-depmode.rb with its entry
# scripts/nfcxx-depmode-main.rb, scripts/nfcxx-mrbbc.rb) against `ruby scripts/nfcxx-depmode.rb`: the defaults, -MD/-MMD,
# the dependency file and target, -MP splitting, arrays in order, empty and repeated keys, values with "=", newlines and
# non-UTF-8 bytes, a long list, and the usage errors. tests/bc2cpp/mrbbc_planner_world.rb runs the cases.
set -euo pipefail
cd "$(dirname "$0")/../.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
ruby_bin=${BC2CPP_RUBY:-ruby}
"$ruby_bin" - > "$work/cases" <<'RUBY'
require 'json'
cases = [
  %w[plan],
  %w[plan depmode=-MD out=a.o std=--c++17 cxx= dfile= dtarget= depphony= srcs=a.cpp],
  %w[plan depmode=-MMD out=dir/a.b.o std=--c++23 cxx=clang++ cflags=-O2 cflags=-DX=1 sysdirs=/s1 sysdirs=/s2 srcs=a.cpp srcs=b.cpp],
  %w[plan depmode=-MD out=noext dfile=x.d dtarget=tgt depphony=-MP],
  ['plan', 'depmode=-MD', 'out=.hidden', 'depphony=  -MP   -MG  ', 'std=c++20'],
  ['plan', 'out=a.o', 'out=b.o', 'std=--c++14', 'std=', 'cflags=', 'srcs=', 'sysdirs='],
  ['plan', 'depmode=-MMD', 'out=dir.d/file', "cflags=-DX=\"a b\"", "cflags=line\nbreak", "srcs=caf\xc3\xa9.cpp".b,
   "srcs=\xff\xfe.cpp".b, "sysdirs=/sp ace"],
  ['plan', 'unknown=1', 'depmode=', 'out=a.o'],
  ['plan', 'depmode=-MD', 'out=a.o', *Array.new(300) { |i| "cflags=-DV#{i}=#{i}" }, *Array.new(100) { |i| "srcs=s#{i}.cpp" }],
  %w[plan noequals], ['plan', ''], ['plan', "bad\xff".b], ['plan', "caf\xc3\xa9".b], %w[plan =value], %w[plan out=a.o bad],
  [], %w[other], %w[Plan out=a.o], [''], ["caf\xc3\xa9".b], ["\xff".b]
]
cases.each do |args|
  puts JSON.generate('args' => args.map { |arg| [arg].pack('m0') })
  puts JSON.generate('args' => args.map { |arg| [arg].pack('m0') }, 'env' => { 'LANG' => 'C.UTF-8' })
end
RUBY
# compiles scripts/nfcxx-depmode.rb and scripts/nfcxx-depmode-main.rb
"$ruby_bin" tests/bc2cpp/mrbbc_planner_world.rb nfcxx-depmode "$work/cases" 4
echo 'PASS mrbbc nfcxx_depmode'
