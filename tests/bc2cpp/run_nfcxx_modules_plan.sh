#!/usr/bin/env bash
# Native mrbbc world of the C++ modules planner (the driver's compiled nfcxx-modules-plan, registered in nfcxx-mrbbc.rb): every case
# must give the Ruby script's stdout bytes, stderr and status. The reply goes to /dev/stdout, so its records are compared too.
# The state's root is a stub repository: its nfcxx-modscan.rb is the real scanner, its nfcxx-modules.rb (the
# module build of a link) prints its arguments and exits 3. The cases: plain sources, unreadable ones, every refusal, a
# partition the scanner's check refuses, -c compiles with and without --module-dir (an interface unit, an import-only unit, a
# module directory that cannot be made), a link and the usage errors. (A missing or bad state is an uncaught error in both, whose
# report differs only in its backtrace; the world leaves it out, as the reports of CRuby 3 and 4 differ in form.)
set -euo pipefail
cd "$(dirname "$0")/../.."
root=$PWD
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
ruby_bin=${BC2CPP_RUBY:-ruby}
"$ruby_bin" - "$work" "$root" <<'RUBY'
require 'fileutils'
work, repo = ARGV
Dir.chdir(work)
FileUtils.mkdir_p(%w[stub/scripts out mods])
FileUtils.ln_s(File.join(repo, 'scripts', 'nfcxx-modscan.rb'), 'stub/scripts/nfcxx-modscan.rb')
File.write('stub/scripts/nfcxx-modules.rb', "puts 'build: ' + ARGV.map { |a| \"[\#{a}]\" }.join(' ')\nwarn 'built'\nexit 3\n")
File.write('plain.cpp', "int main() { return 0; }\n")
File.write('plain2.cpp', "// module is a word here\nint f();\n")
File.write('geom.cppm', "export module geom;\nexport int area(int w, int h) { return w * h; }\n")
File.write('dotted.cppm', "export module a.b_c;\n")
File.write('user.cpp', "import geom;\nint main() { return area(2, 3); }\n")
File.write('part.cppm', "export module geom:detail;\n")
File.write('hdr.cpp', "import <vector>;\n")
File.write('stdimp.cpp', "import std;\n")
File.write('blocker', 'x')
def recs(groups) = groups.map { |name, values| "k#{name}\0" + values.map { |v| "v#{v}\0" }.join }.join
def state(srcs, out: 'out/a.o', moddir: '', std: '--c++20', emit_c: '0', compile_only: '1', cfiles: [], argv: nil)
  recs([['root', ["#{Dir.pwd}/stub"]], ['out', [out]], ['moddir', [moddir]], ['std', [std]], ['emit_c', [emit_c]],
        ['compile_only', [compile_only]], ['cfiles', cfiles], ['srcs', srcs],
        ['argv', argv || ['-c', *srcs, '-o', out]]])
end
states = {
  'plain' => state(%w[plain.cpp plain2.cpp], compile_only: '0'),
  'none' => state([]),
  'missing' => state(%w[nope.cpp plain.cpp]),
  'cxx17' => state(%w[geom.cppm], std: '--c++17'),
  'cxx11' => state(%w[plain.cpp user.cpp], std: '--c++11'),
  'emitc' => state(%w[geom.cppm], emit_c: '1'),
  'cfiles' => state(%w[geom.cppm], cfiles: %w[x.c]),
  'partition' => state(%w[geom.cppm part.cppm]),
  'header_unit' => state(%w[hdr.cpp]),
  'std_import' => state(%w[stdimp.cpp]),
  'two_c' => state(%w[geom.cppm user.cpp]),
  'iface' => state(%w[geom.cppm]),
  'iface_moddir' => state(%w[geom.cppm], moddir: 'mods/new/deep'),
  'dotted' => state(%w[dotted.cppm], out: 'dotted.o'),
  'importer' => state(%w[user.cpp], moddir: 'mods'),
  'blocked' => state(%w[geom.cppm], moddir: 'blocker/sub'),
  'link' => state(%w[geom.cppm user.cpp], out: 'prog', moddir: 'mods', compile_only: '0',
                  argv: ['geom.cppm', 'user.cpp', '-o', 'prog', "-DX=a b\n"]),
  'link_nomoddir' => state(%w[user.cpp], out: 'prog', compile_only: '0'),
  'novalue' => recs([['root', ["#{Dir.pwd}/stub"]], ['srcs', ['plain.cpp']], ['out', []], ['compile_only', []]]),
  'badrec' => "kroot\0q\0",
}
states.each { |name, data| File.binwrite("#{name}.state", data) }
cases = states.keys.reject { |name| name == 'badrec' }.map { |name| "#{name}.state /dev/stdout" }
cases += ['', 'plain.state', 'plain.state /dev/stdout extra']
File.write('cases', cases.reject(&:empty?).join("\n") + "\n")
RUBY
"$ruby_bin" bc2cpp/tools/script_world/compiled_run.rb --backend mrbbc \
  --script scripts/nfcxx-modules-plan-main.rb --reference-script scripts/nfcxx-modules-plan.rb \
  --source scripts/driver-state.rb --source scripts/nfcxx-modules-plan.rb \
  --tail 'nfcxx_modules_plan_main(ARGV)\n' --entry 'nfcxx_modules_plan_main(ARGV)' \
  --cases "$work/cases" --bench 'plain.state /dev/null' --repeat "${PATHB_BENCH_REPEAT:-3}" --chdir "$work"
echo 'PASS mrbbc nfcxx_modules_plan'
