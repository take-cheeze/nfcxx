#!/usr/bin/env bash
# Native world of eccp's argument answers: the compiled helper ecp-arg (scripts/host-sys.rb, scripts/driver-state.rb,
# scripts/ecp-arg.rb and its entry scripts/ecp-arg-main.rb, scripts/nfcxx-mrbbc.rb) against `ruby scripts/ecp-arg.rb`: the one-
# argument form and --batch (moves 0 and 1) on the arguments of tests/nfcxx-ecp-arg/run.sh in a sandbox of files, directories
# and a symbolic link, values with newlines and non-UTF-8 bytes, and the usage errors. tests/bc2cpp/mrbbc_planner_world.rb runs
# the cases.
set -euo pipefail
cd "$(dirname "$0")/../.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
ruby_bin=${BC2CPP_RUBY:-ruby}
sb=$work/sb
mkdir -p "$sb/sub/deep" "$sb/inc" "$sb/lib"
: > "$sb/a.so"; : > "$sb/sub/b.o"; : > "$sb/sub/d.d"; : > "$sb/sub/deep/x"; ln -s sub/deep "$sb/link"
"$ruby_bin" - "$sb" > "$work/cases" <<'RUBY'
require 'json'
sb = ARGV.fetch(0)
args = [
  '-Iinc', '-I', '-Iinc/none', '-Isub', '-L', '-Llib', '-Lnone', '-Wl,', '-Wl,a.so', '-Wl,a.so,', '-Wl,,a.so', '-Wl,a,,b',
  '-Wl,a,,b,,', '-Wl,,', '-Wl,--version-script=a.so', '-Wl,--version-script=none.map', '-Wl,-T,a.so', '-Wl,-soname=libx.so',
  '-Wl,--soname=libx.so', '-Wl,-soname,a.so', '-Wl,-h,a.so', '-Wl,-h,a.so,a.so', '-Wl,--dependency-file=sub/d.d',
  '-Wl,--dependency-file=nodir/x.d', '-Wl,--dependency-file=', '-Wl,--dependency-file=sub', '-Wl,-Map=out.map',
  '-Wl,--Map=sub/out.map', '-Wl,-rpath,sub', '-Wl,-E', 'a.so', 'sub', 'sub/deep/x', './sub/../a.so', 'nothere.c', '', '.',
  '..', '-O2', '--foo=bar', 'name=a.so', 'name=nothere', '-DX=sub', '-Wl,x=sub/d.d', 'link/x', 'link/../a.so', '/', "#{sb}/a.so",
  "sub/line\nbreak", "-Isub/\xff".b, "caf\xc3\xa9.c".b, "-Wl,caf\xc3\xa9,a.so".b, "-Wl,\xff=a.so".b, "trail\n\n"
]
enc = ->(list) { list.map { |arg| [arg].pack('m0') } }
[{}, { 'LANG' => 'C.UTF-8' }].each do |env|
  args.each { |arg| puts JSON.generate('args' => enc.([arg]), 'chdir' => sb, 'env' => env) }
  puts JSON.generate('args' => enc.(['--batch', '1', *args]), 'chdir' => sb, 'env' => env)
  puts JSON.generate('args' => enc.(['--batch', '0', *args]), 'chdir' => sb, 'env' => env)
  [[], %w[a b], %w[--batch], %w[--batch 2 a], %w[--batch 1], %w[--batch 0], ['--batch', ''], %w[--batch], %w[--other x]].each do |a|
    puts JSON.generate('args' => enc.(a), 'chdir' => sb, 'env' => env)
  end
end
RUBY
# compiles scripts/host-sys.rb, scripts/driver-state.rb, scripts/ecp-arg.rb and scripts/ecp-arg-main.rb
"$ruby_bin" tests/bc2cpp/mrbbc_planner_world.rb ecp-arg "$work/cases" 59
echo 'PASS mrbbc nfcxx_ecp_arg'
