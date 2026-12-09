#!/usr/bin/env bash
# Native world of the driver's tool build: the compiled helper nfcxx-ensure-tool (scripts/nfcxx-ensure-tool.rb with its entry
# scripts/nfcxx-ensure-tool-main.rb, scripts/nfcxx-mrbbc.rb) against `ruby scripts/nfcxx-ensure-tool.rb`, in a sandbox reset
# before each side, with a stub ninja that logs its call (to stdout, which the helper sends to stderr) and builds the tool: the
# cases of tests/driver-ensure-tool/run.sh (missing, fresh, stale, a lock held by another build, a failing, a missing and a
# killed ninja, NFCXX_CXX), plus sources that are not sources (a dot file, another extension, a directory), a missing tool
# directory, an output that is not executable and the usage errors. The side effects (the lock, the output) are compared
# too. tests/bc2cpp/mrbbc_planner_world.rb runs the cases.
set -euo pipefail
cd "$(dirname "$0")/../.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
ruby_bin=${BC2CPP_RUBY:-ruby}
sb=$work/sb
mkdir -p "$work/stub" "$sb"
cat > "$work/stub/ninja" <<'EOF'
#!/bin/sh
echo "ninja $* CXX=${CXX-unset}"
echo "ninja: to stderr" >&2
[ -z "${STUB_SIG:-}" ] || kill -"$STUB_SIG" $$
[ "${STUB_RC:-0}" = 0 ] || { echo "ninja: build failed" >&2; exit "$STUB_RC"; }
: > "$STUB_OUT"; chmod +x "$STUB_OUT"
EOF
chmod +x "$work/stub/ninja"
# the sandbox: tools/t with a source from 1999, build/ for the output
cat > "$work/reset" <<'EOF'
rm -rf tools build nobin; mkdir -p tools/t build nobin
printf 'int main(){}\n' > tools/t/main.cpp; touch -d 1999-01-01 tools/t/main.cpp
mkout() { : > build/t; chmod +x build/t; }
EOF
"$ruby_bin" - "$work" > "$work/cases" <<'RUBY'
require 'json'
work = ARGV.fetch(0)
sb = "#{work}/sb"
base = { 'PATH' => "#{work}/stub:/usr/bin:/bin", 'STUB_OUT' => "#{sb}/build/t" }
after = 'echo "lock $([ -d build/t.lock ] && echo present || echo absent) out $([ -x build/t ] && echo executable || echo missing)"'
add = lambda do |setup, env: {}, args: ["#{sb}/tools/t", "#{sb}/build/t"], wait: ''|
  puts JSON.generate('args' => args.map { |a| [a].pack('m0') }, 'chdir' => sb, 'env' => base.merge(env),
                     'setup' => "PATH=/usr/bin:/bin; . #{work}/reset; #{setup}", 'after' => wait + after)
end
add.('')
add.('mkout; touch -d 2001-01-01 build/t')
add.('mkout; touch -d 2000-01-01 build/t; touch -d 2001-01-01 tools/t/main.cpp')
add.('mkout; touch -d 2000-01-01 build/t; touch -d 2001-01-01 tools/t/x.h')
%w[x.c x.hpp x.inc x.rb a.b.cpp].each { |n| add.("mkout; touch -d 2000-01-01 build/t; touch -d 2001-01-01 tools/t/#{n}") }
%w[notes.txt .x.c .c x.cc x.c~ x.C].each { |n| add.("mkout; touch -d 2001-01-01 build/t; touch -d 2002-01-01 tools/t/#{n}") }
add.('mkout; touch -d 2001-01-01 build/t; mkdir tools/t/dir.c; touch -d 2002-01-01 tools/t/dir.c')
add.('mkout; chmod -x build/t; touch -d 2001-01-01 build/t')
add.('', env: { 'STUB_RC' => '3' })
add.('', env: { 'NFCXX_CXX' => 'clang++' })
add.('', env: { 'NFCXX_CXX' => '' })
# (the after waits for the other build, which may still run when the side fails)
add.('mkdir build/t.lock; (sleep 0.5; mkout) >/dev/null 2>&1 &', wait: 'sleep 0.7; ')
add.('', env: { 'PATH' => "#{sb}/nobin" })
add.('', env: { 'STUB_SIG' => 'TERM' })
add.('rm -rf build', args: ["#{sb}/tools/t", "#{sb}/build/sub/t"])
add.('', args: ["#{sb}/tools/none", "#{sb}/build/t"])
add.('mkout; touch -d 2001-01-01 build/t', args: ['tools/t', 'build/t'])
[[], ['one'], %w[a b c]].each { |args| add.('', args: args) }
RUBY
# compiles scripts/nfcxx-ensure-tool.rb and scripts/nfcxx-ensure-tool-main.rb
"$ruby_bin" tests/bc2cpp/mrbbc_planner_world.rb nfcxx-ensure-tool "$work/cases" 1
echo 'PASS mrbbc nfcxx_ensure_tool'
