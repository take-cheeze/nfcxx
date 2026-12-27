#!/usr/bin/env ruby
# frozen_string_literal: true

# The closed world prelude's stand-ins for core methods (tests/mrbbc/runtime/closed_world_prelude.rb): each program of
# tests/mrbbc/prelude compiled after the prelude prints what CRuby prints without it, in two layouts, with default and stress GC.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_prelude.rb [NAME...]
#
# The IL is emitted by the native build of scripts/pathb-qbe-emit.rb when there is a fresh one (scripts/setup-mrbbc-scripts.rb; under
# CRuby that step is three quarters of a build). MRBBC_PRELUDE_NATIVE=1: it is an error when there is none.
# With names, only those programs. MRBBC_PRELUDE_JOBS: how many run at a time (the processors' number by default).
# The programs are emitted by the native build of scripts/pathb-qbe-emit.rb where there is a fresh one
# (scripts/setup-mrbbc-scripts.rb): under Ruby that step is most of the time of the test's hundreds of builds.
require 'etc'
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

ROOT = File.expand_path('../..', __dir__)
EMITTER =
  if ScriptWorldMrbbcBuild.backend == 'qbe'
    out, st = Open3.capture2(RbConfig.ruby, File.join(ROOT, 'scripts/mrb.rb'), '--which', File.join(ROOT, 'scripts/pathb-qbe-emit.rb'))
    out.chomp if st.success? && !out.strip.empty?
  end
abort 'no fresh native build of scripts/pathb-qbe-emit.rb' if ENV['MRBBC_PRELUDE_NATIVE'] == '1' && EMITTER.nil?
PRELUDE = File.join(ROOT, 'tests/mrbbc/runtime/closed_world_prelude.rb')

EMITTER = ScriptWorldMrbbcBuild.native_emitter

# The number of checks of a program, or an exception that says what differs
def check(program, dir)
  name = File.basename(program, '.rb')
  # (without Bundler, whose own thread variables a program run under it sees)
  expected, err, st = Open3.capture3({ 'RUBYOPT' => nil, 'RUBYLIB' => nil }, RbConfig.ruby, '--disable-gems', program)
  raise "reference #{name}: #{err}" unless st.success?

  # `# with: FILE`: another source of the runtime's directory after the prelude
  with = File.read(program).scan(/^# with: (\S+)$/).flatten.map { |file| File.join(File.dirname(PRELUDE), file) }
  %w[8 4].product([nil, '1']).each do |value, threshold|
    exe = File.join(dir, "#{name}-#{value}")
    ScriptWorldMrbbcBuild.build(sources: [PRELUDE, *with, program], output: exe, value: value, emitter: EMITTER) unless File.exist?(exe)
    out, err, st = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold, 'MRBBC_TEST_RUBY' => RbConfig.ruby }, exe)
    raise "layout=#{value} GC=#{threshold.inspect}:\n#{out}#{err}\nwant:\n#{expected}" unless st.success? && err.empty? && out == expected
  end.size
end

programs = Dir[File.join(ROOT, 'tests/mrbbc/prelude/*.rb')].sort
programs.select! { |f| ARGV.include?(File.basename(f, '.rb')) } unless ARGV.empty?
missing = ARGV - programs.map { |f| File.basename(f, '.rb') }
abort "no such program: #{missing.join(', ')}" unless missing.empty?
checks = 0
failed = []
Dir.mktmpdir('mrbbc-prelude') do |dir|
  # the first alone: it builds the runtime's objects that the others share
  queue = programs.drop(1)
  run = lambda do |program|
    done = check(program, dir) # (read after it: the other jobs add to checks meanwhile)
    checks += done
  rescue StandardError, SystemExit => e # (a failed build aborts)
    failed << File.basename(program, '.rb')
    warn "FAIL #{failed.last}: #{e.message}"
  end
  run.call(programs.first)
  jobs = Integer(ENV.fetch('MRBBC_PRELUDE_JOBS', Etc.nprocessors))
  Array.new(jobs) { Thread.new { while (program = queue.shift) do run.call(program) end } }.each(&:join)
end
abort "closed world prelude: #{failed.sort.join(', ')} failed" unless failed.empty?
puts "closed world prelude: #{checks} checks passed (2 layouts, default/stress GC)"
