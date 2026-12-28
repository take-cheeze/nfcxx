#!/usr/bin/env ruby
# frozen_string_literal: true

require 'json'
require 'open3'
require 'yaml'

# Select CI coverage and validate the required aggregate check.
module CiScope
  # These trees have their own jobs in ci.yml (bc2cpp, mrbbc, ocamlbc). Every unlisted path keeps
  # the general compiler suites enabled; Markdown under docs is isolated too.
  ISOLATED_PREFIXES = %w[bc2cpp/ tests/bc2cpp/ tools/mrbbc/ tests/mrbbc/
                         tools/ocamlbc/ tests/ocamlbc/].freeze
  # Inside the isolated trees, what nfcpoly's Ruby engine (scripts/setup-poly-rb.rb) is built from or runs at run time: the
  # lowerer, the runtime with its mruby C API layer, and mrbc_rb. The poly, ffi and uop-poly suites of the general jobs read
  # them, so a change there keeps the general suites enabled. And run_parallel.sh, which runs suites of the general jobs.
  SHARED_PREFIXES = %w[tools/mrbbc/ tests/mrbbc/runtime/ bc2cpp/tools/mrbc_rb/ tests/bc2cpp/run_parallel.sh].freeze
  # Preserve the Path B selection, including all scripts and runtime code.
  # Byte matching and absolute anchors also handle unusual git filenames.
  PATHB = %r{\A(?:be/|3rd/edg\z|scripts/|nfcc/|lib/|tests/run\.sh\z|
    tests/realworld/|\.github/actions/|
    tests/(?:pathb/|pathb-|vectorize/|wasm/|sycl/|amp/|mruby/|cases/|cpp-features/|ehshim/|safeptr/|nfcc/)|nfcc\z|
    tools/pathb-spirv-emit/|tools/qbe-as/|tools/pathb-cg/|tools/pathb-jit/|tests/qbe-as/|tests/il/|nfcxx\z|\.github/workflows/ci\.yml\z|\.github/ci-test-matrix\.yml\z)}nx
  FULL_JOBS = %w[test arm-test borrowck-gate].freeze
  # The macOS arm64 suites: with the general suites on main and manual runs; on a pull request only for a change to what is
  # particular to macOS there (macos?), because hosted macOS runners are scarce (docs/notes/ci-scope-selection.md). Paths:
  # what the job builds (EDG and the JIT), the driver's host and platform code, and the suites it runs.
  MACOS_JOBS = %w[macos-suites].freeze
  MACOS = %r{\A(?:3rd/edg\z|scripts/setup-(?:edg|pathb)\.sh\z|
    be/nfcxx_ldrt\.c\z|nfcxx\z|
    scripts/(?:nfcxx-(?:body|host-cflags|host-libs|gcc-plan|freestanding|freestanding-setup)|gcc-cc|host-sys|
      pathb-(?:jit|ldrt|x87-thunks))\.rb\z|
    tools/pathb-cg/a64|tests/pathb-cg/apple|
    lib/uop/nfcuop_(?:metal|coreml|window|ane|objc|raw)\.|tests/uop/(?:metal/|coreml/|test_metal|test_coreml|test_ane|device_cases|window_cases)|
    tools/pathb-jit/|tests/pathb-jit/|tools/qbe-as/(?:arm64|dwarf|lib|macho)\.cpp\z|
    tests/(?:run\.sh\z|(?:builtins|trace|c|cxx-driver|lib|target)/))}nx
  # Elsewhere in what the job reads, a changed line that names macOS (the Mach-O branch of an emitter, the job itself).
  MACOS_WORD = /darwin|macos|__APPLE__|mach-o/in
  MACOS_READS = %w[be scripts lib tools/pathb-cg tests/cases .github/workflows/ci.yml].freeze
  PATHB_JOBS = %w[pathb-test].freeze
  # The bc2cpp jobs of ci.yml: required whenever bc2cpp_changed is true (or on a manual run).
  BC2CPP_JOBS = %w[mrbc-rb mrbbc-worlds mrbc-snapshot].freeze
  # The mrbbc suites of ci.yml (tests/mrbbc): required whenever mrbbc-changes reports a change to their paths (or on a manual run).
  MRBBC_JOBS = %w[mrbbc].freeze
  # The OCaml front end's suite of ci.yml (tests/ocamlbc): required whenever its filter reports a change (or on a manual run).
  OCAMLBC_JOBS = %w[ocamlbc].freeze
  # The Rust route's suites of ci.yml (tests/mrustc): required whenever its filter reports a change (or on a manual run).
  MRUSTC_JOBS = %w[mrustc].freeze
  # The linker's suites of ci.yml (tests/nfld): required whenever its filter reports a change (or on a manual run).
  NFLD_JOBS = %w[nfld].freeze
  # The bc2cpp self build: selected like BC2CPP_JOBS, except that a manual run starts it only with its self_aot input.
  SELF_AOT_JOB = 'bc2cpp-self-aot'

  # The entries of the `test` job's matrix (ci.yml), one job each. An entry with `gcc_only: true` runs the gcc backend only, which
  # is for pushes to main (GCC_BACKEND in ci.yml): without gcc it is left out, so that leg never starts. The flag itself is not
  # passed on (the steps read the other keys as matrix.<key>).
  TEST_MATRIX = File.expand_path('../.github/ci-test-matrix.yml', __dir__)
  # The entries of the `mrbbc` job's matrix (ci.yml), one job each, named "mrbbc <name>". An entry with `cross: true` is a leg for
  # another target or collector (32-bit Arm, the Cortex-M4, MMTk): a pull request starts it only when a path of the
  # `mrbbc_cross` filter changed (MRBBC_CROSS, from the pathb-changes job); every other run starts it. An entry with
  # `main_only: true` (the full Cortex-M4 suites) is left out of every pull request, and one with `pr_only: true` (their smoke
  # leg) of every other run. The flags themselves are not passed on.
  MRBBC_MATRIX = File.expand_path('../.github/ci-mrbbc-matrix.yml', __dir__)
  MRBBC_LEG_PREFIX = 'mrbbc '

  class DiffError < StandardError; end

  module_function

  def select(event, paths)
    full = event != 'pull_request' || paths.empty? || paths.any? do |path|
      path.start_with?(*SHARED_PREFIXES) ||
        (!path.start_with?(*ISOLATED_PREFIXES) && !(path.start_with?('docs/') && path.end_with?('.md')))
    end
    { 'full_ci' => full.to_s,
      'changed' => (paths.empty? || paths.any? { |path| PATHB.match?(path) }).to_s }
  end

  # Whether the macOS suites run. `lines` yields the changed lines of MACOS_READS; it is asked only when the paths do not decide.
  def macos?(event, paths, full)
    return full if event != 'pull_request' || paths.empty? || !full

    paths.any? { |path| MACOS.match?(path) } || yield.any? { |line| MACOS_WORD.match?(line) }
  end

  def test_matrix(entries, gcc)
    entries.reject { |entry| entry['gcc_only'] && !gcc }.map { |entry| entry.reject { |key, _| key == 'gcc_only' } }
  end

  MRBBC_FLAGS = %w[cross main_only pr_only].freeze

  # `pull` is a pull request with a comparison (mrbbc_pull?); `cross` is mrbbc_cross?.
  def mrbbc_matrix(entries, cross, pull)
    kept = entries.reject do |entry|
      (entry['cross'] && !cross) || (entry['main_only'] && pull) || (entry['pr_only'] && !pull)
    end
    kept.map { |entry| entry.reject { |key, _| MRBBC_FLAGS.include?(key) } }
  end

  # A pull request whose changed paths are known. Without the comparison the run is treated as a push: every full leg starts.
  def mrbbc_pull?(event, paths)
    event == 'pull_request' && !paths.empty?
  end

  # The cross-target legs of the mrbbc job: left out only on a pull request whose changes miss the `mrbbc_cross` filter. A filter
  # that did not report (any value but "false") keeps them, and so does a comparison that is unavailable (no changed paths).
  def mrbbc_cross?(event, paths, env)
    !mrbbc_pull?(event, paths) || env['MRBBC_CROSS'].to_s != 'false'
  end

  # The gcc backend runs on pushes to main (and manual runs of main); GITHUB_REF is set by Actions, and absent in a local run.
  def gcc?(env)
    ref = env['GITHUB_REF'].to_s
    ref.empty? || ref == 'refs/heads/main'
  end

  def changed_paths(base)
    # Include both sides of renames: moving compiler code into docs is still
    # a compiler change. NUL separation preserves spaces and newlines.
    output, error, status = Open3.capture3('git', 'diff', '--no-renames', '--name-only', '-z', base, 'HEAD',
                                          binmode: true)
    raise DiffError, error.strip unless status.success?

    output.split("\0")
  end

  # The added and removed lines under `paths`, without context and file headers.
  def changed_lines(base, paths)
    output, error, status = Open3.capture3('git', 'diff', '--no-renames', '--no-color', '--no-ext-diff', '-U0', base, 'HEAD',
                                          '--', *paths, binmode: true)
    raise DiffError, error.strip unless status.success?

    output.lines.grep(/\A[+-]/n).grep_v(/\A(?:\+\+\+|---) /n)
  end

  def validate(needs, jobs = nil, event = nil)
    selection = needs.fetch('pathb-changes', {})
    raise ArgumentError, 'CI selection did not succeed' unless selection['result'] == 'success'

    outputs = selection.fetch('outputs', {})
    full, pathb = outputs.values_at('full_ci', 'changed')
    unless [full, pathb].all? { |value| %w[true false].include?(value) }
      raise ArgumentError, 'CI selection outputs are missing or invalid'
    end
    if full == 'false' && pathb == 'true'
      raise ArgumentError, 'Path B coverage cannot run without general compiler coverage'
    end

    macos = outputs['macos']
    raise ArgumentError, 'macOS selection output is missing or invalid' unless %w[true false].include?(macos)
    if full == 'false' && macos == 'true'
      raise ArgumentError, 'macOS coverage cannot run without general compiler coverage'
    end
    if macos != full && event != 'pull_request'
      raise ArgumentError, 'only a pull request may leave out the macOS suites'
    end

    bc2cpp_changed, mrbbc_changed = outputs.values_at('bc2cpp_changed', 'mrbbc_changed')
    unless %w[true false].include?(bc2cpp_changed)
      raise ArgumentError, 'bc2cpp selection output is missing or invalid'
    end
    unless %w[true false].include?(mrbbc_changed)
      raise ArgumentError, 'mrbbc selection output is missing or invalid'
    end
    ocamlbc_changed = outputs['ocamlbc_changed']
    unless %w[true false].include?(ocamlbc_changed)
      raise ArgumentError, 'ocamlbc selection output is missing or invalid'
    end
    mrustc_changed = outputs['mrustc_changed']
    unless %w[true false].include?(mrustc_changed)
      raise ArgumentError, 'mrustc selection output is missing or invalid'
    end

    nfld_changed = outputs['nfld_changed']
    unless %w[true false].include?(nfld_changed)
      raise ArgumentError, 'nfld selection output is missing or invalid'
    end

    [[FULL_JOBS, full], [MACOS_JOBS, macos], [PATHB_JOBS, pathb], [BC2CPP_JOBS, bc2cpp_changed],
     [MRBBC_JOBS, mrbbc_changed], [OCAMLBC_JOBS, ocamlbc_changed],
     [MRUSTC_JOBS, mrustc_changed], [NFLD_JOBS, nfld_changed]].each do |names, enabled|
      expected = enabled == 'true' ? 'success' : 'skipped'
      names.each do |name|
        actual = needs.fetch(name, {})['result']
        raise ArgumentError, "#{name}: expected #{expected}, got #{actual.inspect}" unless actual == expected
      end
    end
    self_aot = if bc2cpp_changed == 'false' then %w[skipped]
               elsif event == 'workflow_dispatch' then %w[success skipped]
               else %w[success]
               end
    actual = needs.fetch(SELF_AOT_JOB, {})['result']
    unless self_aot.include?(actual)
      raise ArgumentError, "#{SELF_AOT_JOB}: expected #{self_aot.join(' or ')}, got #{actual.inspect}"
    end
    if full == 'true'
      legs = expected_legs(outputs['test_matrix'], 'test_matrix')
      validate_legs(legs, jobs, 'test') if jobs
    end
    return unless mrbbc_changed == 'true'

    legs = expected_legs(outputs['mrbbc_matrix'], 'mrbbc_matrix').map { |name| MRBBC_LEG_PREFIX + name }
    validate_legs(legs, jobs, 'mrbbc') if jobs
  end

  # The legs of a matrix job that this run was to start: the names in an output of the selection step. `test_matrix` holds the
  # entries of .github/ci-test-matrix.yml that apply to this ref (the `test` job is named after each entry), `mrbbc_matrix`
  # those of .github/ci-mrbbc-matrix.yml that apply to this run (the `mrbbc` job is named "mrbbc <entry>").
  def expected_legs(text, output = 'test_matrix')
    entries = JSON.parse(text.to_s)
    names = entries.is_a?(Array) ? entries.map { |entry| entry.is_a?(Hash) ? entry['name'] : nil } : []
    if names.empty? || names.any? { |name| !name.is_a?(String) || name.empty? } || names.uniq.length != names.length
      raise ArgumentError, "CI selection #{output} is missing, empty, or has unnamed or repeated legs"
    end

    names
  rescue JSON::ParserError
    raise ArgumentError, "CI selection #{output} is not JSON"
  end

  # Every expected leg ran in this run and succeeded. The result of the matrix job alone would also pass a matrix that had lost a
  # leg (a selection that left out an entry it should have kept); `jobs` is the run's job list, [{name, conclusion}, ...].
  def validate_legs(names, jobs, job = 'test')
    raise ArgumentError, 'the job list of this run is not a list' unless jobs.is_a?(Array)

    names.each do |name|
      runs = jobs.select { |job| job.is_a?(Hash) && job['name'] == name }
      raise ArgumentError, "#{job} leg #{name.inspect}: it did not run" if runs.empty?

      bad = runs.find { |job| job['conclusion'] != 'success' }
      raise ArgumentError, "#{job} leg #{name.inspect}: expected success, got #{bad['conclusion'].inspect}" if bad
    end
  end

  def main(args = ARGV, env = ENV)
    case args
    when ['--gate']
      needs = JSON.parse(env.fetch('NEEDS_JSON'))
      file = env.fetch('JOBS_FILE', '')
      jobs = file.empty? ? nil : JSON.parse(File.read(file))
      validate(needs, jobs, env.fetch('GITHUB_EVENT_NAME', ''))
      # With general coverage or the mrbbc job selected the legs are checked, so a run without its job list cannot pass (it
      # fails closed).
      if jobs.nil? && %w[full_ci mrbbc_changed].any? { |key| needs.dig('pathb-changes', 'outputs', key) == 'true' }
        raise ArgumentError, 'the job list of this run (JOBS_FILE) is missing'
      end

      puts 'Every selected CI job and test leg passed; unselected jobs were skipped'
    when []
      base = env.fetch('BASE', '')
      paths = base.empty? || base.match?(/\A0+\z/) ? [] : changed_paths(base)
      event = env.fetch('GITHUB_EVENT_NAME', '')
      selected = select(event, paths)
      selected['test_matrix'] = JSON.generate(test_matrix(YAML.safe_load_file(TEST_MATRIX), gcc?(env)))
      selected['mrbbc_matrix'] = JSON.generate(mrbbc_matrix(YAML.safe_load_file(MRBBC_MATRIX), mrbbc_cross?(event, paths, env),
                                                           mrbbc_pull?(event, paths)))
      selected['macos'] = macos?(event, paths, selected['full_ci'] == 'true') { changed_lines(base, MACOS_READS) }.to_s
      text = selected.map { |key, value| "#{key}=#{value}\n" }.join
      print text
      File.open(env.fetch('GITHUB_OUTPUT'), 'a') { |output| output.write(text) }
    else
      raise ArgumentError, 'usage: ci-scope.rb [--gate]'
    end
  end
end

if $PROGRAM_NAME == __FILE__
  begin
    CiScope.main
  rescue ArgumentError, KeyError, JSON::ParserError, CiScope::DiffError => error
    abort error.message
  end
end
