#!/usr/bin/env bash
# Native world of the host probes: the compiled helper host-sys (scripts/host-sys.rb with its entry scripts/host-sys-main.rb,
# scripts/nfcxx-mrbbc.rb) against `ruby scripts/host-sys.rb`, for every function, with fake host compilers (GCC, Apple clang,
# a clang past EDG's table limit, one without -dumpfullversion, a missing one), NFCXX_SYS_INCLUDES, abs_path on a sandbox and
# the usage errors. tests/bc2cpp/mrbbc_planner_world.rb runs the cases.
set -euo pipefail
cd "$(dirname "$0")/../.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
ruby_bin=${BC2CPP_RUBY:-ruby}
mkdir -p "$work/bin" "$work/sb/sub/deep" "$work/sb/noexec"
: > "$work/sb/a.c"; : > "$work/sb/sub/deep/x"; ln -s sub/deep "$work/sb/link"
cat > "$work/bin/gnu" <<'EOF'
#!/bin/sh
case " $* " in
  *" --version "*) echo "g++ (GCC) 13.3.0"; echo "Copyright (C) 2023" ;;
  *" -dumpfullversion "*) echo 13.3.0 ;;
  *" -E "*) { echo 'ignored'; echo '#include "..." search starts here:'; echo ' /fake/quote'; echo '#include <...> search starts here:';
              echo ' /fake/c++/13'; echo '  /fake/two spaces '; echo '/fake/no-indent';
              echo ' /fake/framework (framework directory)'; echo 'End of search list.'; echo ' /after/end'; } >&2 ;;
esac
EOF
cat > "$work/bin/clang21" <<'EOF'
#!/bin/sh
case " $* " in
  *" --version "*) echo "Apple clang version 21.0.0 (clang-2100.0.123.5)"; echo "Target: arm64-apple-darwin" ;;
  *" -dumpfullversion "*) echo "clang: error: no input files" >&2; exit 1 ;;
  *" -E "*) { echo '#include <...> search starts here:'; echo ' /fake/libcxx'; echo 'End of search list.'; } >&2 ;;
esac
EOF
cat > "$work/bin/clang22" <<'EOF'
#!/bin/sh
case " $* " in
  *" --version "*) echo "clang version 22.1.2" ;;
  *" -dumpfullversion "*) echo 22.1.2 ;;
esac
EOF
cat > "$work/bin/clang_nodump" <<'EOF'
#!/bin/sh
case " $* " in
  *" --version "*) echo "CLANG version 19" ;;
  *) exit 1 ;;
esac
EOF
cat > "$work/bin/silent" <<'EOF'
#!/bin/sh
exit 0
EOF
chmod +x "$work"/bin/*
"$ruby_bin" - "$work" > "$work/cases" <<'RUBY'
require 'json'
work = ARGV.fetch(0)
path = "#{work}/bin:/usr/bin:/bin"
enc = ->(args) { args.map { |arg| [arg].pack('m0') } }
compilers = %w[gnu clang21 clang22 clang_nodump silent absent].map { |c| { 'NFCXX_CXX' => "#{work}/bin/#{c}", 'NFCXX_CC' => "#{work}/bin/#{c}" } }
compilers << { 'NFCXX_CXX' => '' } << {} << { 'NFCXX_CXX' => "#{work}/bin/gnu", 'NFCXX_SYS_INCLUDES' => '/x/one:/x/two:' } <<
  { 'NFCXX_CXX' => "#{work}/bin/gnu", 'NFCXX_SYS_INCLUDES' => '' } << { 'NFCXX_CXX' => "#{work}/bin/gnu", 'NFCXX_SYS_INCLUDES' => '::' }
probes = [%w[host_dialect], %w[host_clang_version], %w[host_gnu_version], %w[host_sys_includes], %w[host_sys_includes c],
          %w[host_sys_includes c++ ignored]]
compilers.each do |env|
  probes.each { |args| puts JSON.generate('args' => enc.(args), 'env' => { 'PATH' => path }.merge(env)) }
end
sb = "#{work}/sb"
paths = ['a.c', 'sub', 'sub/', 'sub/deep/x', './sub/../a.c', 'link/x', 'link/../a.c', 'nodir/x', 'nothere.c', '', '.', '..', '/',
         '//x', "#{sb}/sub/new", 'noexec/x', "sp ace/x", "\xff/x".b, "sub/\xfe".b, "caf\xc3\xa9/x".b]
paths.each { |p| puts JSON.generate('args' => enc.(['abs_path', p]), 'chdir' => sb, 'setup' => 'chmod 0 noexec') }
puts JSON.generate('args' => enc.(['abs_path', 'a.c', 'extra']), 'chdir' => sb)
[[], ['abs_path'], ['bogus'], [''], ["caf\xc3\xa9".b], ["\xff".b], ['host_qbe_target'], ['host_qbe_target', 'x']].each do |args|
  puts JSON.generate('args' => enc.(args))
  puts JSON.generate('args' => enc.(args), 'env' => { 'LANG' => 'C.UTF-8' })
end
RUBY
# compiles scripts/host-sys.rb and scripts/host-sys-main.rb
"$ruby_bin" tests/bc2cpp/mrbbc_planner_world.rb host-sys "$work/cases" 0
echo 'PASS mrbbc nfcxx_host_sys'
