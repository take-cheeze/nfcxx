# frozen_string_literal: true
require_relative 'mrbbc_build'
require_relative 'reference_ruby'
require 'etc'
require 'json'

# The mrbbc script-world route uses the existing shell-word case format and exact CRuby parity.
module ScriptWorldMrbbcRun
  # In a case's argument: a directory of the case's own, empty at first and one for each side. The case then runs twice on each
  # side, the second time with what the first left there, and the files left are compared with the output of both runs.
  SCRATCH = '{scratch}'
  SCRATCH_PARTS = ['first run', 'second run', 'files'].freeze

  def self.run(options)
    raise ArgumentError, '--repeat must be positive' unless options[:repeat].positive?
    source = File.read(options.fetch(:script))
    tail = options.fetch(:tail)
    raise ArgumentError, 'the script no longer ends with its tail' unless source.end_with?(tail)
    chdir = options[:chdir] || Dir.pwd
    cases = File.binread(options.fetch(:cases)).lines.filter_map do |line|
      next if line.strip.empty? || line.start_with?('#')
      if options[:cases_format] == 'base64-json'
        args = JSON.parse(line)
        raise ArgumentError, 'a base64-json case must be an array of base64 argument strings' unless args.is_a?(Array) && args.all? { |arg| arg.is_a?(String) }
        [args.map { |arg| arg.unpack1('m0') }, false]
      else
        uncaught = line.start_with?('!')
        [Shellwords.split(uncaught ? line[1..] : line), uncaught]
      end
    end
    raise ArgumentError, 'the world has no cases' if cases.empty?
    reference = options[:reference_script] || options[:script]
    root = File.expand_path('../../..', __dir__)
    work = File.join(root, 'build/mrbbc-worlds', File.basename(options[:script], '.rb'))
    FileUtils.mkdir_p(work)
    Dir.mktmpdir('world-', work) do |dir|
      program = File.join(dir, 'program.rb')
      File.write(program, source.delete_suffix(tail) + "\n#{options.fetch(:entry)}\n")
      build = lambda do
        started = Process.clock_gettime(Process::CLOCK_MONOTONIC)
        executable = ScriptWorldMrbbcBuild.build(sources: options.fetch(:sources, []) + [program],
                                                 output: File.join(dir, 'script'), return_status: true)
        seconds = Process.clock_gettime(Process::CLOCK_MONOTONIC) - started
        puts format('mrbbc build to executable: %.3f s; %d bytes', seconds, File.size(executable))
        executable
      end
      ruby_env, ruby = ScriptWorldReferenceRuby.command(yjit: false)
      # one case: nil when CRuby and the native build agree, else its DIFF line
      compare = lambda do |(case_args, uncaught), executable|
        args, input = options[:cases_format] == 'base64-json' ? [case_args, ''] : split_stdin(case_args, chdir)
        if args.any? { |arg| arg.include?(SCRATCH) }
          Dir.mktmpdir('scratch-', dir) do |both|
            expected = twice([*ruby, reference], args, File.join(both, 'ruby'), chdir, input, ruby_env)
            actual = twice([executable.call], args, File.join(both, 'mrbbc'), chdir, input)
            next if expected == actual
            next "DIFF #{case_args.inspect}: " + SCRATCH_PARTS.each_with_index.map { |part, i|
              "#{part} #{expected[i] == actual[i] ? 'same' : 'differs'}"
            }.join(', ') + "; Ruby status #{expected[0][2]}, mrbbc status #{actual[0][2]}"
          end
        else
          expected = capture([*ruby, reference, *args], chdir, input, ruby_env)
          actual = capture([executable.call, *args], chdir, input)
          if uncaught
            expected[1] = without_backtrace(expected[1])
            actual[1] = without_backtrace(actual[1], executable.call)
          end
          next if expected == actual
          "DIFF #{case_args.inspect}: Ruby status #{expected[2]}, mrbbc status #{actual[2]}; " \
            "stdout #{expected[0] == actual[0] ? 'same' : 'differs'}, stderr #{expected[1] == actual[1] ? 'same' : 'differs'}"
        end
      end
      jobs = options.fetch(:jobs, 1)
      jobs = Etc.nprocessors if jobs <= 0
      if jobs > 1
        # The build runs beside the cases' CRuby runs, which do not need it; a case's native run waits for it. The DIFF
        # lines come out in case order once every case is done.
        builder = Thread.new { build.call }
        builder.report_on_exception = false
        diffs = Array.new(cases.size)
        queue = Queue.new
        cases.each_index { |i| queue << i }
        queue.close
        Array.new([jobs, cases.size].min) do
          Thread.new do
            Thread.current.report_on_exception = false
            while (i = queue.pop)
              diffs[i] = compare.call(cases[i], -> { builder.value })
            end
          end
        end.each(&:join)
        executable = builder.value
        diffs.compact.each { |line| puts line }
        bad = diffs.count(&:itself)
      else
        executable = build.call
        bad = 0
        cases.each do |kase|
          line = compare.call(kase, -> { executable })
          next unless line
          bad += 1
          puts line
        end
      end
      puts "cases: #{cases.size - bad}/#{cases.size} give the same stdout, stderr and exit status mrbbc as CRuby"
      return 1 unless bad.zero?
      options[:bench].each do |bench|
        args, input = split_stdin(Shellwords.split(bench), chdir)
        puts "benchmark: #{bench} (best of #{options[:repeat]}; includes process startup)"
        { 'mrbbc' => [executable, *args], 'CRuby' => [RbConfig.ruby, reference, *args] }.each do |label, command|
          # the benchmark keeps the plain command: its CRuby time is the one users see
          times = Array.new(options[:repeat]) do
            start = Process.clock_gettime(Process::CLOCK_MONOTONIC)
            _, _, status = capture(command, chdir, input)
            raise "#{label} benchmark exited #{status}, expected #{options[:bench_status]}" unless status == options[:bench_status]
            Process.clock_gettime(Process::CLOCK_MONOTONIC) - start
          end
          puts format('%s: %.6f s', label, times.min)
        end
      end
    end
    0
  end

  def self.split_stdin(args, chdir)
    return [args, ''] unless args.first&.start_with?('<')
    [args.drop(1), File.binread(File.expand_path(args.first[1..], chdir))]
  end

  # [the first run, the second, the files left in SCRATCH_DIR as path => bytes]
  def self.twice(command, args, scratch_dir, chdir, input, env = {})
    FileUtils.mkdir_p(scratch_dir)
    args = args.map { |arg| arg.gsub(SCRATCH) { scratch_dir } }
    runs = Array.new(2) { capture([*command, *args], chdir, input, env) }
    files = Dir.glob('**/*', File::FNM_DOTMATCH, base: scratch_dir).sort
               .select { |path| File.file?(File.join(scratch_dir, path)) }
    [*runs, files.to_h { |path| [path, File.binread(File.join(scratch_dir, path))] }]
  end

  def self.capture(command, chdir, input, env = {})
    out, err, status = Open3.capture3(env, *command, chdir: chdir, stdin_data: input, binmode: true)
    [out, err, status.exitstatus || "signal #{status.termsig}"]
  end

  # An uncaught exception's report without its location: CRuby's "FILE:LINE:in 'Owner#meth': " prefix (or the older
  # "in meth" form) and its "\tfrom" lines, mruby's trace lines, and the native executable's "PATH: " prefix (mrbrt.c
  # prints its argv[0], the path it was started with). The message and the class in parentheses remain.
  def self.without_backtrace(stderr, executable = nil)
    stderr.lines.reject { |line| line.start_with?('trace (most recent call last)') || line.match?(/\A\t(?:\[\d+\]|from )/) }
          .map do |line|
            next line.delete_prefix("#{executable}: ") if executable && line.start_with?("#{executable}: ")
            line.sub(/\A(?:\S+?:\d+|\(unknown\):0)(?::in (?:'[^']*'|\w+))?: /, '')
          end.join
  end
end
