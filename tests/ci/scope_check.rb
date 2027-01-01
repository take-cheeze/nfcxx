#!/usr/bin/env ruby
# frozen_string_literal: true

require 'tmpdir'
require 'fileutils'
require 'rbconfig'
require 'yaml'
require_relative '../../scripts/ci-scope'
require_relative '../../scripts/nfcxx-mrbbc'

SCRIPT = File.expand_path('../../scripts/ci-scope.rb', __dir__)
checks = 0
check = lambda do |label, &test|
  checks += 1
  abort "FAIL #{label}" unless test.call
end
rejects = lambda do |label, &test|
  check.call(label) do
    begin
      test.call
      false
    rescue ArgumentError
      true
    end
  end
end

[%w[bc2cpp/tools/bc2cpp/bc2cpp.rb], %w[tests/bc2cpp/fetch.sh], %w[docs/notes/test.md],
 %w[tests/mrbbc/lower/a.rb], %w[tests/mrbbc/nfcxx/run.sh],
 %w[tools/ocamlbc/ocaml_lower.cpp], %w[tests/ocamlbc/progs/a.ml],
 %w[bc2cpp/new.rb docs/new.md tests/bc2cpp/new.sh], ["docs/notes/\nbe/x.md"],
 ["docs/\xff.md".b]].each do |paths|
  check.call("isolated PR: #{paths.inspect}") do
    CiScope.select('pull_request', paths) == { 'full_ci' => 'false', 'changed' => 'false' }
  end
end

# nfcpoly's Ruby engine is built from the lowerer and the runtime and runs mrbc_rb: the general suites test it
%w[tools/mrbbc/mrb_lower.cpp tests/mrbbc/runtime/mrbrt.c tests/mrbbc/runtime/mruby_compat/mruby.h
   bc2cpp/tools/mrbc_rb/cli.rb].each do |path|
  check.call("shared isolated path keeps the general suites: #{path}") do
    CiScope.select('pull_request', [path])['full_ci'] == 'true'
  end
end

%w[be/new.cpp .github/workflows/ci.yml scripts/ci-scope.rb tests/ci/scope_check.rb
   Gemfile unknown bc2cpp-other/a docs/tool.rb docs/notes/source.patch].each do |path|
  check.call("mixed/unlisted path: #{path}") do
    CiScope.select('pull_request', ['bc2cpp/a.rb', path])['full_ci'] == 'true'
  end
end

%w[scripts/pathb-qbe-emit.rb scripts/new-helper be/a.cpp 3rd/edg
   nfcxx nfcc/driver.c lib/new.c tests/run.sh tests/pathb-ir/a.ir tests/il/a.ssa tests/cases/a.cpp
   tests/mruby/a.sh .github/actions/toolchain/action.yml
   .github/workflows/ci.yml .github/ci-test-matrix.yml].each do |path|
  check.call("Path B dependency: #{path}") do
    CiScope.select('pull_request', [path]) == { 'full_ci' => 'true', 'changed' => 'true' }
  end
end

['push', 'workflow_dispatch', 'merge_group', ''].each do |event|
  check.call("full general coverage for #{event.inspect}") do
    CiScope.select(event, ['docs/a.md'])['full_ci'] == 'true'
  end
end
check.call('empty diff keeps both matrices') do
  CiScope.select('pull_request', []) == { 'full_ci' => 'true', 'changed' => 'true' }
end

# The `test` job's matrix (.github/ci-test-matrix.yml): gcc-only entries exist only where the gcc backend runs.
matrix = YAML.safe_load_file(CiScope::TEST_MATRIX)
names = matrix.map { |entry| entry['name'] }
check.call('matrix entries have a name and a run') { matrix.all? { |entry| entry['name'] && entry['run'] } }
check.call('matrix names are unique') { names.uniq == names }
check.call('entries named (gcc backend) are gcc_only') do
  matrix.all? { |entry| entry['gcc_only'] || !entry['name'].include?('(gcc backend)') }
end
check.call('there are gcc-only entries') { matrix.any? { |entry| entry['gcc_only'] } }
with_gcc = CiScope.test_matrix(matrix, true)
without = CiScope.test_matrix(matrix, false)
check.call('with gcc every entry is kept') { with_gcc.map { |entry| entry['name'] } == names }
check.call('without gcc the gcc-only entries are left out') do
  without.map { |entry| entry['name'] } == matrix.reject { |entry| entry['gcc_only'] }.map { |entry| entry['name'] }
end
check.call('the gcc_only flag is not passed on') { (with_gcc + without).none? { |entry| entry.key?('gcc_only') } }
check.call('other keys are kept') { with_gcc.zip(matrix).all? { |kept, entry| kept == entry.reject { |key, _| key == 'gcc_only' } } }
{ 'refs/heads/main' => true, 'refs/pull/7/merge' => false, 'refs/heads/other' => false, '' => true }.each do |ref, want|
  check.call("gcc backend for GITHUB_REF #{ref.inspect}") { CiScope.gcc?({ 'GITHUB_REF' => ref }) == want }
end
check.call('gcc backend when GITHUB_REF is unset (local run)') { CiScope.gcc?({}) }
workflow = File.read(File.expand_path('../../.github/workflows/ci.yml', __dir__))
check.call('ci.yml takes the test matrix from the selection step') do
  workflow.include?('fromJSON(needs.pathb-changes.outputs.test_matrix)') && workflow.include?('test_matrix: ${{ steps.paths.outputs.test_matrix }}')
end
# What a leg runs from the isolated trees must start the general suites when it changes.
matrix.flat_map { |entry| entry['run'].scan(%r{(?:#{CiScope::ISOLATED_PREFIXES.join('|')})[\w./-]+}) }.uniq.each do |path|
  check.call("a change to #{path}, which a test leg runs, selects the general suites") do
    CiScope.select('pull_request', [path])['full_ci'] == 'true'
  end
end
check.call('ci.yml tests no leg by its name') { !workflow.match?(/if:.*matrix\.name\s*==/) }
check.call('ci.yml has no gcc_only gating (comments aside)') do
  workflow.lines.reject { |line| line.lstrip.start_with?('#') }.none? { |line| line.include?('gcc_only') }
end

# The Ruby scripts the bc2cpp worlds compile are triggers of the bc2cpp workflow: a change to one is a change to its world, and a
# script that the interpreter takes but the compiled build does not (a backtick, ENV, a regexp) must not reach main unchecked.
# Every scripts/NAME.rb that a tests/bc2cpp/run_*.sh names has to be in the push and pull_request paths, and every script in them
# has to be one a run script names.
repo = File.expand_path('../..', __dir__)
world_scripts = Dir[File.join(repo, 'tests/bc2cpp/run_*.sh')].flat_map do |file|
  File.read(file).scan(%r{(?<![\w/.-])scripts/([A-Za-z0-9_-]+\.rb)}).flatten
end.uniq.select { |name| File.file?(File.join(repo, 'scripts', name)) }.sort
ci_workflow = YAML.safe_load(workflow)
ci_bases = ci_workflow['jobs'].values.flat_map { |job| job['steps'] || [] }.filter_map { |step| step.dig('env', 'BASE') }
check.call('every diff of a pull request starts at the main it was merged into (HEAD^1)') do
  ci_bases.length == 2 && ci_bases.uniq == ["${{ github.event_name == 'pull_request' && 'HEAD^1' || github.event.before }}"]
end
bc2cpp_filter = YAML.safe_load(ci_workflow.fetch('jobs').fetch('pathb-changes').fetch('steps')
                                          .map { |step| step.fetch('with', {})['filters'] }.compact.first)
listed = bc2cpp_filter.fetch('bc2cpp').grep(%r{\Ascripts/[^*/]+\.rb\z}).map { |path| path.delete_prefix('scripts/') }
check.call('bc2cpp worlds name scripts') { world_scripts.length > 10 }
check.call("bc2cpp paths include every script a world compiles (#{(world_scripts - listed).join(' ')})") { (world_scripts - listed).empty? }
# scripts/mrb.rb is the launcher that runs the native builds of the world scripts (tests/mrb-mrbbc), not a world script itself
launchers = %w[mrb.rb]
# the entries that mrb.rb's native builds compile after their world's script (scripts/nfcxx-mrbbc.rb, MRB_SCRIPT_LIST: a script
# that is also a library, such as pathb-ssa.rb), which the mrbc-rb job builds and checks
native_entries = NfcxxMrbbc::MRB_SCRIPT_LIST.flat_map { |h| h.build.drop(1) }.map { |path| path.delete_prefix('scripts/') }
check.call("bc2cpp paths include the native builds' entries (#{(native_entries - listed).join(' ')})") { (native_entries - listed).empty? }
check.call("bc2cpp paths name only scripts a world compiles (#{(listed - world_scripts - launchers - native_entries).join(' ')})") do
  (listed - world_scripts - launchers - native_entries).empty?
end

LEGS = ['cases (QBE and gcc backends)', 'uop core and numpy (QBE backend)'].freeze
MRBBC_LEGS = ['reader and runtime (values 8, 4 and 16)', 'Cortex-M4 (qemu) value cases'].freeze

def outcomes(full, pathb, bc2cpp = false, mrbbc = false, ocamlbc = false, mrustc = false, nfld = false)
  needs = { 'pathb-changes' => { 'result' => 'success', 'outputs' => {
    'full_ci' => full.to_s, 'changed' => pathb.to_s, 'macos' => full.to_s,
    'test_matrix' => JSON.generate(LEGS.map { |name| { 'name' => name, 'run' => 'true' } }),
    'bc2cpp_changed' => bc2cpp.to_s,
    'mrbbc_changed' => mrbbc.to_s,
    'mrbbc_matrix' => JSON.generate(MRBBC_LEGS.map { |name| { 'name' => name, 'run' => 'true' } }),
    'ocamlbc_changed' => ocamlbc.to_s,
    'mrustc_changed' => mrustc.to_s,
    'nfld_changed' => nfld.to_s
  } } }
  [[CiScope::FULL_JOBS, full], [CiScope::MACOS_JOBS, full], [CiScope::PATHB_JOBS, pathb], [CiScope::BC2CPP_JOBS, bc2cpp],
   [CiScope::MRBBC_JOBS, mrbbc], [CiScope::OCAMLBC_JOBS, ocamlbc],
   [CiScope::MRUSTC_JOBS, mrustc], [CiScope::NFLD_JOBS, nfld]].each do |names, enabled|
    names.each { |name| needs[name] = { 'result' => enabled ? 'success' : 'skipped' } }
  end
  needs[CiScope::SELF_AOT_JOB] = { 'result' => bc2cpp ? 'success' : 'skipped' }
  needs
end

# macOS: a pull request runs its suites only for what is particular to macOS; everything else that has the general suites has them.
macos = ->(event, paths, full = true, lines = []) { CiScope.macos?(event, paths, full) { lines } }
%w[3rd/edg scripts/setup-edg.sh scripts/nfcxx-host-libs.rb scripts/pathb-ldrt.rb
   be/nfcxx_ldrt.c nfcxx tests/run.sh tests/lib/run.sh tests/c/a.c
   lib/uop/nfcuop_metal.cpp lib/uop/nfcuop_objc.hpp
   tests/uop/coreml/run.sh tests/uop/device_cases.hpp lib/uop/nfcuop_window.hpp tests/uop/window_cases.hpp
   tools/pathb-cg/a64-isel.cpp tests/pathb-cg/apple/abi.cpp
   scripts/pathb-jit.rb tools/pathb-jit/macho.cpp tests/pathb-jit/all.sh tools/qbe-as/macho.cpp].each do |path|
  check.call("macOS on a pull request: #{path}") { macos.call('pull_request', ['docs/a.md', path]) }
end
%w[scripts/pathb-borrowck.rb be/nfcxx_ir.c lib/uop/a.cpp tests/cases/a.cpp scripts/setup-mruby.rb nfcc/driver.c
   .github/workflows/ci.yml tests/lib2/a tests/cpp/run.sh tools/pathb-cg/csky-isel.cpp
   tools/qbe-as/riscv64.cpp tests/qbe-as/run.sh].each do |path|
  check.call("no macOS on a pull request: #{path}") { !macos.call('pull_request', [path], true, ["+int x;\n"]) }
end
["+#ifdef __APPLE__\n", "-  if host.darwin?\n", "+    runs-on: macos-15\n", "+// Mach-O \xff\n".b].each do |line|
  check.call("macOS on a pull request: changed line #{line.inspect}") { macos.call('pull_request', ['be/nfcxx_ir.c'], true, ["+a\n", line]) }
end
%w[push workflow_dispatch merge_group].each do |event|
  check.call("macOS on #{event}") { macos.call(event, ['scripts/pathb-borrowck.rb']) }
end
check.call('macOS without a comparison') { macos.call('pull_request', []) }
check.call('no macOS without the general suites') { !macos.call('pull_request', ['docs/a.md'], false, ["+macOS\n"]) && !macos.call('push', [], false) }
left_out = outcomes(true, true)
left_out['pathb-changes']['outputs']['macos'] = 'false'
rejects.call('macOS left out: a job that ran anyway is a selection mismatch') { CiScope.validate(left_out, nil, 'pull_request') }
left_out['macos-suites']['result'] = 'skipped'
check.call('pull request: macOS may be left out') { CiScope.validate(left_out, nil, 'pull_request'); true }
%w[push workflow_dispatch].each do |event|
  rejects.call("#{event}: macOS may not be left out") { CiScope.validate(left_out, nil, event) }
end
%w[skipped failure cancelled].each do |status|
  needs = outcomes(true, true)
  needs['macos-suites']['result'] = status
  rejects.call("macOS selected: job #{status}") { CiScope.validate(needs, nil, 'pull_request') }
end
[nil, '', 'yes'].each do |value|
  needs = outcomes(true, true)
  needs['pathb-changes']['outputs']['macos'] = value
  rejects.call("invalid macos=#{value.inspect}") { CiScope.validate(needs, nil, 'pull_request') }
end
needs = outcomes(false, false)
needs['pathb-changes']['outputs']['macos'] = 'true'
rejects.call('macOS without the general suites') { CiScope.validate(needs, nil, 'pull_request') }

# self-aot: a manual run starts it only with its self_aot input, so there it may be skipped even with bc2cpp selected.
dispatch = outcomes(false, false, true)
dispatch[CiScope::SELF_AOT_JOB]['result'] = 'skipped'
check.call('manual run: self-aot may be skipped') { CiScope.validate(dispatch, nil, 'workflow_dispatch'); true }
rejects.call('pull request: self-aot skipped with bc2cpp selected') { CiScope.validate(dispatch, nil, 'pull_request') }
dispatch[CiScope::SELF_AOT_JOB]['result'] = 'failure'
rejects.call('manual run: self-aot failure') { CiScope.validate(dispatch, nil, 'workflow_dispatch') }

# mrbbc: its job is selected by its own filter, alone or with the rest, and must have run (not been skipped) when selected.
check.call('mrbbc change alone: its job is required') { CiScope.validate(outcomes(false, false, false, true), nil, 'pull_request'); true }
check.call('mrbbc change with the rest: its job is required') { CiScope.validate(outcomes(true, true, true, true), nil, 'pull_request'); true }
%w[skipped failure cancelled].each do |status|
  needs = outcomes(false, false, false, true)
  needs['mrbbc']['result'] = status
  rejects.call("mrbbc change: job #{status}") { CiScope.validate(needs, nil, 'pull_request') }
end
needs = outcomes(false, false, false, false)
needs['mrbbc']['result'] = 'success'
rejects.call('no mrbbc change: a job that ran anyway is a selection mismatch') { CiScope.validate(needs, nil, 'pull_request') }
['', 'unknown', nil, true].each do |value|
  needs = outcomes(false, false, false, true)
  needs['pathb-changes']['outputs']['mrbbc_changed'] = value
  rejects.call("invalid mrbbc changed=#{value.inspect}") { CiScope.validate(needs) }
end

# ocamlbc: its job is selected by its own filter, alone or with the rest, and must have run when selected.
check.call('ocamlbc change alone: its job is required') { CiScope.validate(outcomes(false, false, false, false, true), nil, 'pull_request'); true }
check.call('ocamlbc change with the rest: its job is required') { CiScope.validate(outcomes(true, true, true, true, true), nil, 'pull_request'); true }
%w[skipped failure cancelled].each do |status|
  needs = outcomes(false, false, false, false, true)
  needs['ocamlbc']['result'] = status
  rejects.call("ocamlbc change: job #{status}") { CiScope.validate(needs, nil, 'pull_request') }
end
needs = outcomes(false, false)
needs['ocamlbc']['result'] = 'success'
rejects.call('no ocamlbc change: a job that ran anyway is a selection mismatch') { CiScope.validate(needs, nil, 'pull_request') }
['', 'unknown', nil, true].each do |value|
  needs = outcomes(false, false, false, false, true)
  needs['pathb-changes']['outputs']['ocamlbc_changed'] = value
  rejects.call("invalid ocamlbc changed=#{value.inspect}") { CiScope.validate(needs) }
end
ocamlbc_filter = YAML.safe_load(ci_workflow.fetch('jobs').fetch('pathb-changes').fetch('steps')
                                           .map { |step| step.fetch('with', {})['filters'] }.compact.first).fetch('ocamlbc')
ocamlbc_matches = lambda do |path|
  ocamlbc_filter.any? do |glob|
    glob.end_with?('/**') ? path.start_with?(glob.delete_suffix('**')) : File.fnmatch?(glob, path, File::FNM_PATHNAME)
  end
end
# What the suite reads ($root/PATH in tests/ocamlbc/run.sh and in the build script it runs), and the build inputs.
ocamlbc_read = %w[tests/ocamlbc/run.sh scripts/ocaml-build.sh].flat_map do |file|
  File.read(File.join(repo, file)).scan(%r{\$root/([\w./-]+)}).flatten
end.uniq.reject { |path| path.start_with?('build/') }.map do |path|
  File.directory?(File.join(repo, path)) ? "#{path}/a" : path
end
check.call('the ocamlbc scripts name repository paths') { ocamlbc_read.length >= 3 }
check.call("the ocamlbc filter covers what the suite reads (#{ocamlbc_read.reject(&ocamlbc_matches).join(' ')})") do
  ocamlbc_read.all?(&ocamlbc_matches)
end
%w[tools/ocamlbc/ocaml_lower.cpp tools/ocamlbc/runtime/ocamlrt_ox.c tests/ocamlbc/progs-ox/effects.ml
   scripts/nfcxx-ocaml.rb scripts/pathb-qbe-emit.rb scripts/pathb-cg.rb tools/pathb-cg/main.cpp scripts/mrb.rb
   .github/workflows/ci.yml scripts/ci-scope.rb].each do |path|
  check.call("the ocamlbc filter covers #{path}") { ocamlbc_matches.call(path) }
end
%w[tools/mrbbc/mrb_lower.cpp bc2cpp/tools/bc2cpp/bc2cpp.rb docs/notes/ocaml-pathb.md].each do |path|
  check.call("the ocamlbc filter leaves out #{path}") { !ocamlbc_matches.call(path) }
end
check.call('the ocamlbc job runs tests/ocamlbc/run.sh') do
  ci_workflow.fetch('jobs').fetch('ocamlbc').fetch('steps').any? { |step| step['run'].to_s.include?('tests/ocamlbc/run.sh') }
end
check.call('no separate ocamlbc workflow') { !File.exist?(File.join(repo, '.github/workflows/ocamlbc.yml')) }

# nfld: as ocamlbc, its job is selected by its own filter and must have run when selected.
check.call('nfld change alone: its job is required') { CiScope.validate(outcomes(false, false, false, false, false, false, true), nil, 'pull_request'); true }
%w[skipped failure cancelled].each do |status|
  needs = outcomes(false, false, false, false, false, false, true)
  needs['nfld']['result'] = status
  rejects.call("nfld change: job #{status}") { CiScope.validate(needs, nil, 'pull_request') }
end
needs = outcomes(false, false)
needs['nfld']['result'] = 'success'
rejects.call('no nfld change: a job that ran anyway is a selection mismatch') { CiScope.validate(needs, nil, 'pull_request') }
['', 'unknown', nil, true].each do |value|
  needs = outcomes(false, false, false, false, false, false, true)
  needs['pathb-changes']['outputs']['nfld_changed'] = value
  rejects.call("invalid nfld changed=#{value.inspect}") { CiScope.validate(needs) }
end
nfld_filter = YAML.safe_load(ci_workflow.fetch('jobs').fetch('pathb-changes').fetch('steps')
                                        .map { |step| step.fetch('with', {})['filters'] }.compact.first).fetch('nfld')
nfld_matches = lambda do |path|
  nfld_filter.any? do |glob|
    glob.end_with?('/**') ? path.start_with?(glob.delete_suffix('**')) : File.fnmatch?(glob, path, File::FNM_PATHNAME)
  end
end
# What the suites read ($repo/PATH in tests/nfld) and what the native build is made of (tools/mrbbc, its runtime, its launcher)
nfld_read = Dir[File.join(repo, 'tests/nfld/*.sh')].flat_map { |file| File.read(file).scan(%r{\$repo["']?/([\w./-]+)}).flatten }
                                                  .uniq.reject { |path| path.start_with?('build/') }.map do |path|
  File.directory?(File.join(repo, path)) ? "#{path.chomp('/')}/a" : path
end
check.call('the nfld suites name repository paths') { nfld_read.length >= 4 }
check.call("the nfld filter covers what the suites read (#{nfld_read.reject(&nfld_matches).join(' ')})") { nfld_read.all?(&nfld_matches) }
%w[scripts/nfld.rb scripts/nfld-lto.rb scripts/nfld-aarch64.rb scripts/nfld-macho.rb scripts/nfld-macho-link.rb scripts/nfld-macho-partial.rb scripts/nfld-script.rb scripts/nfld-zstd.rb scripts/nfld-riscv.rb scripts/nfld-deflate.rb scripts/nfld-zstd-out.rb scripts/nfld-emit.rb scripts/nfld-debugfile.rb scripts/nfld-codec.c scripts/nfld-codec.natives scripts/nfld-codec-ruby.rb scripts/nfld-main.rb scripts/nfld-bin/ld tests/nfld/main.cpp tools/mrbbc/mrb_lower.cpp tests/mrbbc/runtime/mrbrt.c
   scripts/nfcxx-mrbbc.rb scripts/setup-mrbbc-scripts.rb scripts/pathb-qbe-emit.rb .github/workflows/ci.yml scripts/ci-scope.rb].each do |path|
  check.call("the nfld filter covers #{path}") { nfld_matches.call(path) }
end
%w[docs/notes/nfld.md tools/ocamlbc/ocaml_lower.cpp lib/ast/rb/a.rb].each do |path|
  check.call("the nfld filter leaves out #{path}") { !nfld_matches.call(path) }
end
Dir[File.join(repo, 'tests/nfld/*.sh')].map { |file| File.basename(file) }.grep_v(/\A(?:lib|options|gnu|aarch64|script|riscv|compress|emit|mold-options)\.sh\z/).each do |file| # (run.sh runs the others)
  check.call("the nfld job runs tests/nfld/#{file}") do
    ci_workflow.fetch('jobs').fetch('nfld').fetch('steps').any? { |step| step['run'].to_s.include?("tests/nfld/#{file}") }
  end
end
%w[options gnu aarch64 script riscv compress emit mold-options].each do |name|
  check.call("run.sh runs #{name}.sh") { File.read(File.join(repo, 'tests/nfld/run.sh')).include?("\"$here/#{name}.sh\"") }
end

# mrustc: as ocamlbc, its job is selected by its own filter and must have run when selected.
check.call('mrustc change alone: its job is required') { CiScope.validate(outcomes(false, false, false, false, false, true), nil, 'pull_request'); true }
%w[skipped failure cancelled].each do |status|
  needs = outcomes(false, false, false, false, false, true)
  needs['mrustc']['result'] = status
  rejects.call("mrustc change: job #{status}") { CiScope.validate(needs, nil, 'pull_request') }
end
needs = outcomes(false, false)
needs['mrustc']['result'] = 'success'
rejects.call('no mrustc change: a job that ran anyway is a selection mismatch') { CiScope.validate(needs, nil, 'pull_request') }
['', 'unknown', nil, true].each do |value|
  needs = outcomes(false, false, false, false, false, true)
  needs['pathb-changes']['outputs']['mrustc_changed'] = value
  rejects.call("invalid mrustc changed=#{value.inspect}") { CiScope.validate(needs) }
end
mrustc_filter = YAML.safe_load(ci_workflow.fetch('jobs').fetch('pathb-changes').fetch('steps')
                                          .map { |step| step.fetch('with', {})['filters'] }.compact.first).fetch('mrustc')
mrustc_matches = lambda do |path|
  mrustc_filter.any? do |glob|
    glob.end_with?('/**') ? path.start_with?(glob.delete_suffix('**')) : File.fnmatch?(glob, path, File::FNM_PATHNAME)
  end
end
# The scripts that the driver, the session and the setup name, and the ones the two compiled helpers are built from.
mrustc_sources = Dir[File.join(repo, 'scripts/{mrustc-*.{sh,rb},monomir-*.rb,setup-mrustc*}')]
mrustc_read = mrustc_sources.flat_map do |file|
  File.read(file).scan(%r{(?<![\w/.-])scripts/([\w.-]+\.(?:rb|sh|cpp|hpp|patch))}).flatten.map { |name| "scripts/#{name}" } +
    File.read(file).scan(/require_relative "([\w-]+)"/).flatten.map { |name| "scripts/#{name}.rb" }
end
mrustc_read += (NfcxxMrbbc::HELPER_LIST + NfcxxMrbbc::MRB_SCRIPT_LIST)
               .select { |h| %w[pathb-ssa-build monomir-to-pathb].include?(h.name) }.flat_map(&:build)
mrustc_read = mrustc_read.uniq.select { |path| File.file?(File.join(repo, path)) }
# (the helpers' build itself has its suites in the mrbbc and bc2cpp jobs; the rest are other routes that a comment names)
mrustc_other = %w[scripts/setup-mrbbc-scripts.sh scripts/setup-mrbbc-scripts.rb scripts/pathb-cc.rb scripts/pathb-qbe-emit.rb
                  scripts/pathb-ldrt.rb]
check.call('the mrustc scripts name repository paths') { mrustc_read.length > 20 }
mrustc_missing = mrustc_read.reject(&mrustc_matches) - mrustc_other
check.call("the mrustc filter covers what the route runs (#{mrustc_missing.join(' ')})") { mrustc_missing.empty? }
%w[tests/mrustc/speed.rs tests/mrustc/bench/hash.rs scripts/mrustc-instances.patch scripts/pathb-ssa-build
   scripts/ci/trim-mrustc.sh .github/workflows/ci.yml].each do |path|
  check.call("the mrustc filter covers #{path}") { mrustc_matches.call(path) }
end
%w[scripts/pathb-wasm-emit.rb tools/mrbbc/mrb_lower.cpp docs/notes/mrustc-speed.md].each do |path|
  check.call("the mrustc filter leaves out #{path}") { !mrustc_matches.call(path) }
end
# Every suite in tests/mrustc is run by run-all.sh, which the job runs.
mrustc_all = File.read(File.join(repo, 'tests/mrustc/run-all.sh'))
mrustc_suites = Dir[File.join(repo, 'tests/mrustc/run-*.{sh,py}')].map { |file| File.basename(file) } - %w[run-all.sh]
check.call('tests/mrustc has suites') { mrustc_suites.length >= 8 }
check.call("run-all.sh runs every suite (#{mrustc_suites.reject { |name| mrustc_all.include?("tests/mrustc/#{name}") }.join(' ')})") do
  mrustc_suites.all? { |name| mrustc_all.include?("tests/mrustc/#{name}") } && mrustc_all.include?('tests/mrustc/check-*.rb')
end
check.call('the mrustc job runs tests/mrustc/run-all.sh') do
  ci_workflow.fetch('jobs').fetch('mrustc').fetch('steps').any? { |step| step['run'].to_s.include?('tests/mrustc/run-all.sh') }
end

# The mrbbc filter (ci.yml, pathb-changes) covers what the suites read: every repository path a tests/mrbbc/*/run.sh names as
# $root/PATH, and, for a build output, the scripts and submodules that build it. The job runs every suite, and the lowering
# in each value layout and under GC stress.
mrbbc_filter = YAML.safe_load(ci_workflow.fetch('jobs').fetch('pathb-changes').fetch('steps')
                                         .map { |step| step.fetch('with', {})['filters'] }.compact.first).fetch('mrbbc')
mrbbc_built_by = { 'build/mruby-tool' => %w[scripts/setup-mruby.sh scripts/mruby-tool-config.rb scripts/mruby-ninja.rb
                                            3rd/mruby-onig-regexp 3rd/mruby-json],
                   'build/pathb-cg' => %w[scripts/pathb-cg.rb tools/pathb-cg/main.cpp],
                   # the bc2cpp world (tests/mrbbc/world_dump/run.sh checks bc2cpp's side of a trace when it is fetched)
                   'build/bc2cpp' => %w[tests/bc2cpp/fetch.sh],
                   # the Naraku cross builds of the C backend's targets (armhf, the Wio's Cortex-M4F)
                   'build/mrbbc-naraku-armhf' => %w[tests/mrbbc/runtime/naraku.sh 3rd/naraku],
                   'build/mrbbc-naraku-m4f' => %w[tests/mrbbc/runtime/naraku.sh 3rd/naraku] }
# tests/nfcast-rb/run.sh runs in the mrbbc job too (nfcast-rb's tier over the lowering suite's programs)
mrbbc_runs = (Dir[File.join(repo, 'tests/mrbbc/*/run.sh')] + [File.join(repo, 'tests/nfcast-rb/run.sh')]).sort
mrbbc_read = mrbbc_runs.flat_map { |file| File.read(file).scan(%r{\$root/([\w./-]+)}).flatten }.uniq.flat_map do |path|
  built = mrbbc_built_by.keys.find { |dir| path == dir || path.start_with?("#{dir}/") }
  if built then mrbbc_built_by.fetch(built)
  elsif path.start_with?('build/') then abort "FAIL mrbbc: #{path} is a build output with no entry in mrbbc_built_by"
  elsif File.directory?(File.join(repo, path)) then ["#{path}/a"]
  else [path]
  end
end
# A trailing /** is any path under the directory, as in paths-filter; otherwise the glob is one path.
mrbbc_matches = lambda do |path|
  mrbbc_filter.any? do |glob|
    glob.end_with?('/**') ? path.start_with?(glob.delete_suffix('**')) : File.fnmatch?(glob, path, File::FNM_PATHNAME)
  end
end
check.call('the mrbbc run scripts name repository paths') { mrbbc_runs.length >= 3 && mrbbc_read.length > 5 }
check.call("the mrbbc filter covers what the suites read (#{mrbbc_read.reject(&mrbbc_matches).join(' ')})") do
  mrbbc_read.all?(&mrbbc_matches)
end
%w[tools/mrbbc/mrb_lower.cpp tests/mrbbc/lower/new.rb tests/mrbbc/runtime/mrbrt.c bc2cpp/tools/mrbc_rb/cli.rb
   .github/workflows/ci.yml scripts/ci-scope.rb lib/ast/rb/nfcast_rb.cpp bc2cpp/tools/script_world/mrbbc_runtime_cache.rb]
  .each do |path|
  check.call("the mrbbc filter covers #{path}") { mrbbc_matches.call(path) }
end
%w[bc2cpp/tools/bc2cpp/bc2cpp.rb tools/lua54bc/a.cpp docs/notes/mrbbc-pathb.md].each do |path|
  check.call("the mrbbc filter leaves out #{path}") { !mrbbc_matches.call(path) }
end
# The `mrbbc` job's matrix (.github/ci-mrbbc-matrix.yml): the cross-target entries start on a pull request only when the
# `mrbbc_cross` filter reports a change; every other run starts every entry.
mrbbc_matrix = YAML.safe_load_file(CiScope::MRBBC_MATRIX)
mrbbc_names = mrbbc_matrix.map { |entry| entry['name'] }
check.call('mrbbc matrix entries have a name and a run') { mrbbc_matrix.all? { |entry| entry['name'] && entry['run'] } }
check.call('mrbbc matrix names are unique') { mrbbc_names.uniq == mrbbc_names }
check.call('mrbbc matrix entries have known keys') { mrbbc_matrix.all? { |entry| (entry.keys - %w[name run arm tools cross main_only pr_only]).empty? } }
mrbbc_cross_legs = mrbbc_matrix.select { |entry| entry['cross'] }
check.call('there are cross-target mrbbc entries, and host ones') do
  !mrbbc_cross_legs.empty? && mrbbc_cross_legs.length < mrbbc_matrix.length
end
check.call('the host entries name no other target or collector') do
  mrbbc_matrix.all? { |entry| entry['cross'] || !(entry['arm'] || entry['run'].match?(/MRBBC_TARGET=|mmtk/)) }
end
check.call('the cross entries are those for an Arm target or MMTk') do
  mrbbc_cross_legs.all? { |entry| entry['arm'] || entry['run'].match?(/MRBBC_TARGET=|mmtk/) }
end
# all_mrbbc: a push to main or a manual run. pull_mrbbc: a pull request that touches the cross filter. host_mrbbc: one that
# does not.
all_mrbbc = CiScope.mrbbc_matrix(mrbbc_matrix, true, false)
pull_mrbbc = CiScope.mrbbc_matrix(mrbbc_matrix, true, true)
host_mrbbc = CiScope.mrbbc_matrix(mrbbc_matrix, false, true)
names_of = ->(entries) { entries.map { |entry| entry['name'] } }
check.call('main and manual runs keep every mrbbc entry but the pull request ones') do
  names_of.call(all_mrbbc) == names_of.call(mrbbc_matrix.reject { |entry| entry['pr_only'] })
end
check.call('a pull request in the cross filter leaves out the main-only entries') do
  names_of.call(pull_mrbbc) == names_of.call(mrbbc_matrix.reject { |entry| entry['main_only'] })
end
check.call('a pull request outside the cross filter runs the host entries') do
  names_of.call(host_mrbbc) == names_of.call(mrbbc_matrix.reject { |entry| entry['cross'] })
end
check.call('the main-only and pull request entries are cross ones, and no entry is both') do
  mrbbc_matrix.all? { |entry| (!entry['main_only'] && !entry['pr_only']) || (entry['cross'] && !(entry['main_only'] && entry['pr_only'])) }
end
check.call('there are main-only entries') { mrbbc_matrix.any? { |entry| entry['main_only'] } }
# A target whose full suites are for main keeps a leg on pull requests, and that leg runs fixtures the full suites run too.
target_of = ->(entry) { entry['run'][/MRBBC_TARGET=([\w-]+)/, 1] }
check.call('each target with main-only entries has a pull request entry') do
  mrbbc_matrix.select { |entry| entry['main_only'] }.map(&target_of).uniq.all? do |target|
    target && mrbbc_matrix.any? { |entry| entry['pr_only'] && target_of.call(entry) == target }
  end
end
check.call('each pull request entry stands in for main-only ones of its target') do
  mrbbc_matrix.select { |entry| entry['pr_only'] }.all? do |entry|
    target_of.call(entry) && mrbbc_matrix.any? { |other| other['main_only'] && target_of.call(other) == target_of.call(entry) }
  end
end
check.call('the selection flags are not passed on') do
  (all_mrbbc + pull_mrbbc + host_mrbbc).none? { |entry| CiScope::MRBBC_FLAGS.any? { |flag| entry.key?(flag) } }
end
check.call('other mrbbc keys are kept') do
  kept = mrbbc_matrix.reject { |entry| entry['pr_only'] }
  all_mrbbc.zip(kept).all? { |got, entry| got == entry.reject { |key, _| CiScope::MRBBC_FLAGS.include?(key) } }
end
[['pull_request', %w[a], true], ['pull_request', [], false], ['push', %w[a], false], ['workflow_dispatch', %w[a], false],
 ['merge_group', %w[a], false], ['', %w[a], false]].each do |event, paths, want|
  check.call("mrbbc pull request legs for #{event.inspect}, #{paths.length} paths") { CiScope.mrbbc_pull?(event, paths) == want }
end
[['pull_request', %w[a], 'false', false], ['pull_request', %w[a], 'true', true], ['pull_request', %w[a], '', true],
 ['pull_request', %w[a], nil, true], ['pull_request', [], 'false', true], ['push', %w[a], 'false', true],
 ['workflow_dispatch', %w[a], 'false', true], ['merge_group', %w[a], 'false', true], ['', %w[a], 'false', true]]
  .each do |event, paths, value, want|
  check.call("mrbbc cross legs for #{event.inspect}, #{paths.length} paths, MRBBC_CROSS=#{value.inspect}") do
    CiScope.mrbbc_cross?(event, paths, value.nil? ? {} : { 'MRBBC_CROSS' => value }) == want
  end
end
check.call('ci.yml takes the mrbbc matrix from the selection step') do
  workflow.include?('fromJSON(needs.pathb-changes.outputs.mrbbc_matrix)') &&
    workflow.include?('mrbbc_matrix: ${{ steps.paths.outputs.mrbbc_matrix }}') &&
    workflow.include?('MRBBC_CROSS: ${{ steps.filter.outputs.mrbbc_cross }}')
end
check.call('ci.yml names the mrbbc legs with the prefix the gate expects') do
  ci_workflow.fetch('jobs').fetch('mrbbc')['name'] == "#{CiScope::MRBBC_LEG_PREFIX}${{ matrix.name }}"
end
# The cross filter: inside the mrbbc filter (a cross leg cannot be asked for in a run without the mrbbc job), and covering what
# the cross legs build for their targets.
mrbbc_cross_filter = YAML.safe_load(ci_workflow.fetch('jobs').fetch('pathb-changes').fetch('steps')
                                               .map { |step| step.fetch('with', {})['filters'] }.compact.first).fetch('mrbbc_cross')
check.call("the mrbbc filter holds every path of the cross filter (#{(mrbbc_cross_filter - mrbbc_filter).join(' ')})") do
  (mrbbc_cross_filter - mrbbc_filter).empty?
end
mrbbc_cross_matches = lambda do |path|
  mrbbc_cross_filter.any? do |glob|
    glob.end_with?('/**') ? path.start_with?(glob.delete_suffix('**')) : File.fnmatch?(glob, path, File::FNM_PATHNAME)
  end
end
%w[tools/mrbbc/mrb_lower.cpp tests/mrbbc/lower/new.rb tests/mrbbc/runtime/mrbrt.c tests/mrbbc/cortex-m4/startup.c
   tests/mrbbc/mmtk/run.sh tools/mmtk-mrbbc/build.sh tests/lua54bc/mmtk/gc_test.c bc2cpp/tools/mrbc_rb/cli.rb
   scripts/pathb-c-emit.rb 3rd/naraku tools/common/pathb_text.hpp .github/ci-mrbbc-matrix.yml].each do |path|
  check.call("the mrbbc cross filter covers #{path}") { mrbbc_cross_matches.call(path) }
end
%w[.github/workflows/ci.yml scripts/ci-scope.rb Gemfile scripts/pathb-qbe-emit.rb
   lib/ast/rb/nfcast_rb.cpp tools/qbe-as/main.c scripts/mrbbc-world-dump.rb scripts/mrbbc-codegen scripts/pathb-cg.rb
   tools/pathb-cg/opt.cpp].each do |path|
  check.call("the mrbbc cross filter leaves out #{path} (the host legs cover it)") do
    mrbbc_matches.call(path) && !mrbbc_cross_matches.call(path)
  end
end
mrbbc_legs = mrbbc_matrix.map { |leg| leg.fetch('run') }
mrbbc_text = mrbbc_legs.join("\n")
host_text = host_mrbbc.map { |leg| leg.fetch('run') }.join("\n")
(mrbbc_runs - [File.join(repo, 'tests/mrbbc/mmtk/run.sh')]).each do |file|
  name = file.delete_prefix("#{repo}/")
  check.call("the host mrbbc legs run #{name}") { host_text.include?(name) }
end
mrbbc_runs.each do |file|
  name = file.delete_prefix("#{repo}/")
  check.call("the mrbbc job runs #{name}") { mrbbc_text.include?(name) }
end
# (the layouts, GC stress and the default layout are checked on the host legs: they run on every pull request of the job)
check.call('every mrbbc lowering runs under bundle exec (Prism 1.9.0)') do
  mrbbc_text.lines.grep(%r{^(?!\s*#).*tests/mrbbc/lower/run\.sh}).all? { |line| line.include?('bundle exec ') }
end
lowering = host_text.lines.grep(%r{tests/mrbbc/lower/run\.sh})
%w[4 16].each do |value|
  check.call("the mrbbc job lowers in value layout #{value}") { lowering.any? { |line| line.include?("MRBBC_VALUE=#{value} ") } }
end
check.call('the mrbbc job lowers in the default value layout') { lowering.any? { |line| !line.include?('MRBBC_VALUE=') } }
check.call('the mrbbc job lowers under GC stress') { lowering.any? { |line| line.include?('MRBBC_GC_THRESHOLD=1 ') } }
check.call('the mrbbc lowering runs under bundle exec (Prism 1.9.0)') { lowering.all? { |line| line.include?('bundle exec ') } }

# The third value is bc2cpp-changes: false + true is a change to bc2cpp/ alone, where only the bc2cpp jobs are selected.
[[true, true, true], [true, true, false], [true, false, true], [true, false, false], [false, false, true], [false, false, false]]
  .each do |full, pathb, bc2cpp|
  original = outcomes(full, pathb, bc2cpp)
  check.call("valid gate #{full}/#{pathb}/#{bc2cpp}") { CiScope.validate(original); true }
  original.each_key do |name|
    ['failure', 'cancelled', 'skipped', 'success', nil].each do |status|
      next if status == original[name]['result']

      needs = Marshal.load(Marshal.dump(original))
      needs[name]['result'] = status
      rejects.call("gate #{full}/#{pathb}/#{bc2cpp}: #{name} #{status.inspect}") { CiScope.validate(needs) }
    end
    needs = Marshal.load(Marshal.dump(original))
    needs.delete(name)
    rejects.call("missing #{name}") { CiScope.validate(needs) }
  end
end

%w[full_ci changed].each do |key|
  ['', 'unknown', nil, true].each do |value|
    needs = outcomes(true, true)
    needs['pathb-changes']['outputs'][key] = value
    rejects.call("invalid #{key}=#{value.inspect}") { CiScope.validate(needs) }
  end
end
['', 'unknown', nil, true].each do |value|
  needs = outcomes(true, true, true)
  needs['pathb-changes']['outputs']['bc2cpp_changed'] = value
  rejects.call("invalid bc2cpp changed=#{value.inspect}") { CiScope.validate(needs) }
end
rejects.call('inconsistent selection') { CiScope.validate(outcomes(false, true)) }

# The legs of the test matrix: each leg the selection names must have run in this run and succeeded.
jobs_of = ->(conclusions = {}) { LEGS.map { |name| { 'name' => name, 'conclusion' => conclusions.fetch(name, 'success') } } + [{ 'name' => 'build', 'conclusion' => 'success' }] }
check.call('gate accepts every leg succeeding') { CiScope.validate(outcomes(true, true), jobs_of.call); true }
check.call('gate without a job list checks the jobs only') { CiScope.validate(outcomes(true, true)); true }
check.call('gate accepts the legs of a run that left general coverage out') { CiScope.validate(outcomes(false, false), []); true }
LEGS.each do |leg|
  %w[failure cancelled skipped].each do |conclusion|
    rejects.call("leg #{leg}: #{conclusion}") { CiScope.validate(outcomes(true, true), jobs_of.call(leg => conclusion)) }
  end
  rejects.call("leg #{leg}: no conclusion yet") { CiScope.validate(outcomes(true, true), jobs_of.call(leg => nil)) }
  rejects.call("leg #{leg}: did not run") { CiScope.validate(outcomes(true, true), jobs_of.call.reject { |job| job['name'] == leg }) }
end
check.call('a leg that ran twice passes only when every run passed') do
  jobs = jobs_of.call + [{ 'name' => LEGS.first, 'conclusion' => 'failure' }]
  begin
    CiScope.validate(outcomes(true, true), jobs)
    false
  rescue ArgumentError
    true
  end
end
rejects.call('an empty job list') { CiScope.validate(outcomes(true, true), []) }

# The legs of the mrbbc matrix: with the job selected, each leg the selection names must have run (as "mrbbc <name>") and
# succeeded; the cross-target legs a pull request left out are not in the output, so they are not expected.
mrbbc_jobs_of = ->(conclusions = {}) { MRBBC_LEGS.map { |name| { 'name' => "mrbbc #{name}", 'conclusion' => conclusions.fetch(name, 'success') } } }
check.call('gate accepts every mrbbc leg succeeding') { CiScope.validate(outcomes(false, false, false, true), mrbbc_jobs_of.call); true }
check.call('gate accepts the test and mrbbc legs together') do
  CiScope.validate(outcomes(true, true, true, true), jobs_of.call + mrbbc_jobs_of.call)
  true
end
rejects.call('mrbbc selected: test legs without the mrbbc ones') { CiScope.validate(outcomes(true, true, true, true), jobs_of.call) }
MRBBC_LEGS.each do |leg|
  %w[failure cancelled skipped].each do |conclusion|
    rejects.call("mrbbc leg #{leg}: #{conclusion}") { CiScope.validate(outcomes(false, false, false, true), mrbbc_jobs_of.call(leg => conclusion)) }
  end
  rejects.call("mrbbc leg #{leg}: did not run") do
    CiScope.validate(outcomes(false, false, false, true), mrbbc_jobs_of.call.reject { |job| job['name'] == "mrbbc #{leg}" })
  end
  rejects.call("mrbbc leg #{leg}: a job of that name without the prefix does not count") do
    jobs = mrbbc_jobs_of.call.reject { |job| job['name'] == "mrbbc #{leg}" } + [{ 'name' => leg, 'conclusion' => 'success' }]
    CiScope.validate(outcomes(false, false, false, true), jobs)
  end
end
check.call('a selection that left the cross legs out expects the host legs only') do
  needs = outcomes(false, false, false, true)
  needs['pathb-changes']['outputs']['mrbbc_matrix'] = JSON.generate([{ 'name' => MRBBC_LEGS.first, 'run' => 'true' }])
  CiScope.validate(needs, mrbbc_jobs_of.call.first(1))
  true
end
[nil, '', 'not json', '[]', '{}', '[{"run":"x"}]', '[{"name":""}]', '[{"name":"a"},{"name":"a"}]', '[1]'].each do |value|
  needs = outcomes(false, false, false, true)
  needs['pathb-changes']['outputs']['mrbbc_matrix'] = value
  rejects.call("invalid mrbbc_matrix #{value.inspect}") { CiScope.validate(needs, mrbbc_jobs_of.call) }
end
check.call('mrbbc_matrix is not read when the mrbbc job is left out') do
  needs = outcomes(true, true)
  needs['pathb-changes']['outputs'].delete('mrbbc_matrix')
  CiScope.validate(needs, jobs_of.call)
  true
end
rejects.call('a job list that is not a list') { CiScope.validate(outcomes(true, true), { 'jobs' => [] }) }
[nil, '', 'not json', '[]', '{}', '[{"run":"x"}]', '[{"name":""}]', '[{"name":"a"},{"name":"a"}]', '[1]'].each do |value|
  needs = outcomes(true, true)
  needs['pathb-changes']['outputs']['test_matrix'] = value
  rejects.call("invalid test_matrix #{value.inspect}") { CiScope.validate(needs, jobs_of.call) }
end
check.call('test_matrix is not read when general coverage is left out') do
  needs = outcomes(false, false)
  needs['pathb-changes']['outputs'].delete('test_matrix')
  CiScope.validate(needs)
  true
end

env = { 'NEEDS_JSON' => JSON.generate(outcomes(false, false)) }
_, error, status = Open3.capture3(env, RbConfig.ruby, SCRIPT, '--gate')
check.call('gate CLI accepts authorized skips') { status.success? && error.empty? }
needs = outcomes(true, true)
needs['test']['result'] = 'cancelled'
env['NEEDS_JSON'] = JSON.generate(needs)
_, error, status = Open3.capture3(env, RbConfig.ruby, SCRIPT, '--gate')
check.call('gate CLI rejects cancellation') do
  !status.success? && error.include?('test: expected success, got "cancelled"')
end

Dir.mktmpdir('ci-scope-gate') do |directory|
  file = File.join(directory, 'jobs.json')
  gate = lambda do |needs, jobs|
    env = { 'NEEDS_JSON' => JSON.generate(needs), 'JOBS_FILE' => jobs.nil? ? '' : file }
    File.write(file, JSON.generate(jobs)) unless jobs.nil?
    Open3.capture3(env, RbConfig.ruby, SCRIPT, '--gate')
  end
  _, error, status = gate.call(outcomes(true, true), jobs_of.call)
  check.call('gate CLI accepts every selected job and leg') { status.success? && error.empty? }
  _, error, status = gate.call(outcomes(true, true), jobs_of.call(LEGS.last => 'failure'))
  check.call('gate CLI rejects a failed leg') { !status.success? && error.include?("test leg #{LEGS.last.inspect}: expected success") }
  _, error, status = gate.call(outcomes(true, true), jobs_of.call.reject { |job| job['name'] == LEGS.first })
  check.call('gate CLI rejects a leg that did not run') { !status.success? && error.include?("test leg #{LEGS.first.inspect}: it did not run") }
  _, error, status = gate.call(outcomes(true, true), nil)
  check.call('gate CLI rejects a run without its job list') { !status.success? && error.include?('the job list of this run (JOBS_FILE) is missing') }
  _, error, status = gate.call(outcomes(false, false), nil)
  check.call('gate CLI needs no job list when general coverage is left out') { status.success? && error.empty? }
  _, error, status = gate.call(outcomes(false, false, false, true), mrbbc_jobs_of.call)
  check.call('gate CLI accepts the mrbbc legs') { status.success? && error.empty? }
  _, error, status = gate.call(outcomes(false, false, false, true), mrbbc_jobs_of.call(MRBBC_LEGS.last => 'failure'))
  check.call('gate CLI rejects a failed mrbbc leg') do
    !status.success? && error.include?("mrbbc leg #{"mrbbc #{MRBBC_LEGS.last}".inspect}: expected success")
  end
  _, error, status = gate.call(outcomes(false, false, false, true), nil)
  check.call('gate CLI rejects an mrbbc run without its job list') do
    !status.success? && error.include?('the job list of this run (JOBS_FILE) is missing')
  end
end

workflow_gate = workflow[/^  build-and-test:.*?(?=^  \S)/m].to_s
check.call('ci.yml lists the jobs of the run for the gate') do
  workflow_gate.include?('actions: read') && workflow_gate.include?('filter=latest') && workflow_gate.include?('JOBS_FILE: ${{ runner.temp }}/jobs.json')
end

Dir.mktmpdir('ci-scope') do |directory|
  git = lambda do |*args|
    output, error, status = Open3.capture3(
      'git', '-c', 'user.name=CI', '-c', 'user.email=ci@example.invalid',
      '-c', 'commit.gpgsign=false', *args, chdir: directory
    )
    abort error unless status.success?
    output.strip
  end
  git.call('init')
  FileUtils.mkdir_p(File.join(directory, 'be'))
  File.write(File.join(directory, 'be/original.cpp'), "compiler code\n")
  git.call('add', '.')
  git.call('commit', '-qm', 'base')
  base = git.call('rev-parse', 'HEAD')
  FileUtils.mkdir_p(File.join(directory, 'docs'))
  File.rename(File.join(directory, 'be/original.cpp'), File.join(directory, "docs/new\nname.md"))
  git.call('add', '-A')
  git.call('commit', '-qm', 'rename')
  Dir.chdir(directory) do
    paths = CiScope.changed_paths(base)
    check.call('rename reports both names with newline preserved') do
      paths.sort == ['be/original.cpp', "docs/new\nname.md"].sort
    end
    check.call('rename into docs retains general coverage') do
      CiScope.select('pull_request', paths)['full_ci'] == 'true'
    end
    output_path = File.join(directory, 'outputs')
    env = { 'BASE' => base, 'GITHUB_EVENT_NAME' => 'pull_request', 'GITHUB_OUTPUT' => output_path }
    _, error, status = Open3.capture3(env, RbConfig.ruby, SCRIPT)
    check.call('selector CLI writes both outputs') do
      status.success? && error.empty? && File.read(output_path).lines.first(2) == ["full_ci=true\n", "changed=true\n"] &&
        File.read(output_path).lines[2].to_s.start_with?('test_matrix=[')
    end
    selected_mrbbc = lambda do |cross|
      File.delete(output_path) if File.exist?(output_path)
      _, _, status = Open3.capture3(env.merge('MRBBC_CROSS' => cross), RbConfig.ruby, SCRIPT)
      line = File.read(output_path).lines.find { |text| text.start_with?('mrbbc_matrix=') }
      status.success? && line ? JSON.parse(line.delete_prefix('mrbbc_matrix=')).map { |entry| entry['name'] } : nil
    end
    check.call('selector CLI leaves the cross mrbbc legs out of a pull request that misses their filter') do
      selected_mrbbc.call('false') == host_mrbbc.map { |entry| entry['name'] }
    end
    check.call('selector CLI keeps the cross legs of a pull request when their filter reports a change') do
      selected_mrbbc.call('true') == pull_mrbbc.map { |entry| entry['name'] }
    end
    selected_macos = lambda do |text|
      File.write(File.join(directory, 'lib', 'platform.c'), text)
      git.call('add', '-A')
      git.call('commit', '-qm', 'platform')
      File.delete(output_path) if File.exist?(output_path)
      _, _, status = Open3.capture3(env.merge('BASE' => 'HEAD~1'), RbConfig.ruby, SCRIPT)
      status.success? ? File.read(output_path)[/^macos=(.*)$/, 1] : nil
    end
    FileUtils.mkdir_p(File.join(directory, 'lib'))
    check.call('selector CLI: macOS for a changed line that names it, not for its neighbours') do
      selected_macos.call("#ifdef __APPLE__\nint a;\n#endif\n") == 'true' &&
        selected_macos.call("#ifdef __APPLE__\nint b;\n#endif\n") == 'false'
    end
    # A pull request's checkout: its branch merged into a main that has moved on since the branch started.
    git.call('checkout', '-qfb', 'change', 'HEAD~1')
    File.write(File.join(directory, 'lib', 'mine.c'), "int mine;\n")
    git.call('add', '-A')
    git.call('commit', '-qm', 'mine')
    git.call('checkout', '-qf', '-')
    File.write(File.join(directory, 'nfcxx'), "someone else's change\n")
    git.call('add', '-A')
    git.call('commit', '-qm', 'main moves on')
    git.call('merge', '-q', '--no-ff', '-m', 'merge', 'change')
    check.call("a pull request's diff leaves out what main gained meanwhile") do
      CiScope.changed_paths('HEAD^1') == ['lib/mine.c']
    end
    check.call('missing base fails the diff') do
      begin
        CiScope.changed_paths('missing-base')
        false
      rescue CiScope::DiffError
        true
      end
    end
  end
end

puts "CI scope: #{checks} checks passed"
