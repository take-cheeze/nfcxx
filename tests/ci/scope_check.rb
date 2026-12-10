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
 %w[tools/cext2mrbgem/a.rb], %w[tests/cext2mrbgem/run.sh],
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

%w[scripts/pathb-qbe-emit.rb scripts/new-helper be/a.cpp 3rd/edg 3rd/qbe
   nfcxx nfcc/driver.c lib/new.c tests/run.sh tests/pathb-ir/a.ir tests/cases/a.cpp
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

def outcomes(full, pathb, bc2cpp = false, cext = false, mrbbc = false, ocamlbc = false)
  needs = { 'pathb-changes' => { 'result' => 'success', 'outputs' => {
    'full_ci' => full.to_s, 'changed' => pathb.to_s,
    'test_matrix' => JSON.generate(LEGS.map { |name| { 'name' => name, 'run' => 'true' } }),
    'bc2cpp_changed' => bc2cpp.to_s,
    'cext2mrbgem_changed' => cext.to_s,
    'mrbbc_changed' => mrbbc.to_s,
    'ocamlbc_changed' => ocamlbc.to_s
  } } }
  [[CiScope::FULL_JOBS, full], [CiScope::PATHB_JOBS, pathb], [CiScope::BC2CPP_JOBS, bc2cpp], [CiScope::CEXT_JOBS, cext],
   [CiScope::MRBBC_JOBS, mrbbc], [CiScope::OCAMLBC_JOBS, ocamlbc]].each do |names, enabled|
    names.each { |name| needs[name] = { 'result' => enabled ? 'success' : 'skipped' } }
  end
  needs[CiScope::SELF_AOT_JOB] = { 'result' => bc2cpp ? 'success' : 'skipped' }
  needs
end

# self-aot: a manual run starts it only with its self_aot input, so there it may be skipped even with bc2cpp selected.
dispatch = outcomes(false, false, true)
dispatch[CiScope::SELF_AOT_JOB]['result'] = 'skipped'
check.call('manual run: self-aot may be skipped') { CiScope.validate(dispatch, nil, 'workflow_dispatch'); true }
rejects.call('pull request: self-aot skipped with bc2cpp selected') { CiScope.validate(dispatch, nil, 'pull_request') }
dispatch[CiScope::SELF_AOT_JOB]['result'] = 'failure'
rejects.call('manual run: self-aot failure') { CiScope.validate(dispatch, nil, 'workflow_dispatch') }

# cext2mrbgem: its job is selected by its own filter, alone or with the rest.
check.call('cext2mrbgem change alone: its job is required') { CiScope.validate(outcomes(false, false, false, true), nil, 'pull_request'); true }
cext_skipped = outcomes(false, false, false, true)
cext_skipped['cext2mrbgem']['result'] = 'skipped'
rejects.call('cext2mrbgem change: job skipped') { CiScope.validate(cext_skipped, nil, 'pull_request') }
check.call('no cext2mrbgem change: its job may be skipped') { CiScope.validate(outcomes(true, true, true, false), nil, 'pull_request'); true }

# mrbbc: its job is selected by its own filter, alone or with the rest, and must have run (not been skipped) when selected.
check.call('mrbbc change alone: its job is required') { CiScope.validate(outcomes(false, false, false, false, true), nil, 'pull_request'); true }
check.call('mrbbc change with the rest: its job is required') { CiScope.validate(outcomes(true, true, true, true, true), nil, 'pull_request'); true }
%w[skipped failure cancelled].each do |status|
  needs = outcomes(false, false, false, false, true)
  needs['mrbbc']['result'] = status
  rejects.call("mrbbc change: job #{status}") { CiScope.validate(needs, nil, 'pull_request') }
end
needs = outcomes(false, false, false, false, false)
needs['mrbbc']['result'] = 'success'
rejects.call('no mrbbc change: a job that ran anyway is a selection mismatch') { CiScope.validate(needs, nil, 'pull_request') }
['', 'unknown', nil, true].each do |value|
  needs = outcomes(false, false, false, false, true)
  needs['pathb-changes']['outputs']['mrbbc_changed'] = value
  rejects.call("invalid mrbbc changed=#{value.inspect}") { CiScope.validate(needs) }
end

# ocamlbc: its job is selected by its own filter, alone or with the rest, and must have run when selected.
check.call('ocamlbc change alone: its job is required') { CiScope.validate(outcomes(false, false, false, false, false, true), nil, 'pull_request'); true }
check.call('ocamlbc change with the rest: its job is required') { CiScope.validate(outcomes(true, true, true, true, true, true), nil, 'pull_request'); true }
%w[skipped failure cancelled].each do |status|
  needs = outcomes(false, false, false, false, false, true)
  needs['ocamlbc']['result'] = status
  rejects.call("ocamlbc change: job #{status}") { CiScope.validate(needs, nil, 'pull_request') }
end
needs = outcomes(false, false)
needs['ocamlbc']['result'] = 'success'
rejects.call('no ocamlbc change: a job that ran anyway is a selection mismatch') { CiScope.validate(needs, nil, 'pull_request') }
['', 'unknown', nil, true].each do |value|
  needs = outcomes(false, false, false, false, false, true)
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
   scripts/nfcxx-ocaml.rb scripts/pathb-qbe-emit.rb scripts/setup-qbe.sh 3rd/qbe scripts/mrb.rb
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

# The mrbbc filter (ci.yml, pathb-changes) covers what the suites read: every repository path a tests/mrbbc/*/run.sh names as
# $root/PATH, and, for a build output, the scripts and submodules that build it. The job runs every suite, and the lowering
# in each value layout and under GC stress.
mrbbc_filter = YAML.safe_load(ci_workflow.fetch('jobs').fetch('pathb-changes').fetch('steps')
                                         .map { |step| step.fetch('with', {})['filters'] }.compact.first).fetch('mrbbc')
mrbbc_built_by = { 'build/mruby-tool' => %w[scripts/setup-mruby.sh scripts/mruby-tool-config.rb scripts/mruby-ninja.rb
                                            3rd/mruby-onig-regexp 3rd/mruby-json],
                   'build/qbe' => %w[scripts/setup-qbe.sh 3rd/qbe],
                   # the bc2cpp world (tests/mrbbc/world_dump/run.sh checks bc2cpp's side of a trace when it is fetched)
                   'build/bc2cpp' => %w[tests/bc2cpp/fetch.sh],
                   # the Onigmo cross builds of the C backend's targets (armhf, the Wio's Cortex-M4F)
                   'build/mrbbc-onigmo-armhf' => %w[tests/mrbbc/runtime/onigmo.sh 3rd/mruby-onig-regexp],
                   'build/mrbbc-onigmo-m4f' => %w[tests/mrbbc/runtime/onigmo.sh 3rd/mruby-onig-regexp] }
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
mrbbc_legs = ci_workflow.fetch('jobs').fetch('mrbbc').fetch('strategy').fetch('matrix').fetch('include').map { |leg| leg.fetch('run') }
mrbbc_text = mrbbc_legs.join("\n")
mrbbc_runs.each do |file|
  name = file.delete_prefix("#{repo}/")
  check.call("the mrbbc job runs #{name}") { mrbbc_text.include?(name) }
end
lowering = mrbbc_text.lines.grep(%r{tests/mrbbc/lower/run\.sh})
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
