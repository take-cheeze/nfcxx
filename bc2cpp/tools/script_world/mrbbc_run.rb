# frozen_string_literal: true
require_relative 'mrbbc_build'
require_relative 'reference_ruby'
require 'json'

# The mrbbc script-world route uses the existing shell-word case format and exact CRuby parity.
module ScriptWorldMrbbcRun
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
      started = Process.clock_gettime(Process::CLOCK_MONOTONIC)
      executable = ScriptWorldMrbbcBuild.build(sources: options.fetch(:sources, []) + [program],
                                               output: File.join(dir, 'script'), return_status: true)
      seconds = Process.clock_gettime(Process::CLOCK_MONOTONIC) - started
      puts format('mrbbc build to executable: %.3f s; %d bytes', seconds, File.size(executable))
      ruby_env, ruby = ScriptWorldReferenceRuby.command
      bad = 0
      cases.each do |case_args, uncaught|
        args, input = options[:cases_format] == 'base64-json' ? [case_args, ''] : split_stdin(case_args, chdir)
        expected = capture([*ruby, reference, *args], chdir, input, ruby_env)
        actual = capture([executable, *args], chdir, input)
        if uncaught
          expected[1] = without_backtrace(expected[1])
          actual[1] = without_backtrace(actual[1], executable)
        end
        next if expected == actual
        bad += 1
        puts "DIFF #{case_args.inspect}: Ruby status #{expected[2]}, mrbbc status #{actual[2]}; " \
             "stdout #{expected[0] == actual[0] ? 'same' : 'differs'}, stderr #{expected[1] == actual[1] ? 'same' : 'differs'}"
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
