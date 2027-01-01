#!/usr/bin/env ruby
# frozen_string_literal: true

# The closed world prelude's stand-ins for core methods (tests/mrbbc/runtime/closed_world_prelude.rb): each program of
# tests/mrbbc/prelude compiled after the prelude prints what CRuby prints without it, in two layouts, with default and stress GC.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_prelude.rb [NAME...]
#
# With names, only those programs. MRBBC_PRELUDE_JOBS: how many run at a time (the processors' number by default).
# MRBBC_PRELUDE_SHARD=I/N: only every Nth program, from the Ith (CI runs the shards on machines of their own).
# The programs are emitted by the native build of scripts/pathb-qbe-emit.rb where there is a fresh one
# (scripts/setup-mrbbc-scripts.rb): under Ruby that step is most of the time of the test's hundreds of builds.
# MRBBC_PRELUDE_NATIVE=1: it is an error when there is none.
require 'etc'
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

ROOT = File.expand_path('../..', __dir__)
PRELUDE = File.join(ROOT, 'tests/mrbbc/runtime/closed_world_prelude.rb')

EMITTER = ScriptWorldMrbbcBuild.native_emitter
abort 'no fresh native build of scripts/pathb-qbe-emit.rb' if ENV['MRBBC_PRELUDE_NATIVE'] == '1' && EMITTER.nil?

# The number of checks of a program, or an exception that says what differs
def check(program, dir)
  name = File.basename(program, '.rb')
  # (without Bundler, whose own thread variables a program run under it sees)
  expected, err, st = Open3.capture3({ 'RUBYOPT' => nil, 'RUBYLIB' => nil }, RbConfig.ruby, '--disable-gems', program)
  raise "reference #{name}: #{err}" unless st.success?

  # `# with: FILE`: another source of the runtime's directory after the prelude
  with = File.read(program).scan(/^# with: (\S+)$/).flatten.map { |file| File.join(File.dirname(PRELUDE), file) }
  # `# no-const-final`: a program that reassigns or removes a constant (mrbbc_lower's --no-const-final)
  const_final = !File.read(program).include?("\n# no-const-final\n")
  # `# allow-core-redef`: a program that defines a core class's method again, which the closed world otherwise refuses
  # (mrbbc_lower's --allow-core-redef)
  allow_core_redef = File.read(program).include?("\n# allow-core-redef\n")
  %w[8 4].product([nil, '1']).each do |value, threshold|
    exe = File.join(dir, "#{name}-#{value}")
    ScriptWorldMrbbcBuild.build(sources: [PRELUDE, *with, program], output: exe, value: value, emitter: EMITTER, const_final: const_final,
                               allow_core_redef: allow_core_redef) unless File.exist?(exe)
    out, err, st = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold, 'MRBBC_TEST_RUBY' => RbConfig.ruby }, exe)
    raise "layout=#{value} GC=#{threshold.inspect}:\n#{out}#{err}\nwant:\n#{expected}" unless st.success? && err.empty? && out == expected
  end.size
end

programs = Dir[File.join(ROOT, 'tests/mrbbc/prelude/*.rb')].sort
programs.select! { |f| ARGV.include?(File.basename(f, '.rb')) } unless ARGV.empty?
missing = ARGV - programs.map { |f| File.basename(f, '.rb') }
abort "no such program: #{missing.join(', ')}" unless missing.empty?
if (shard = ENV['MRBBC_PRELUDE_SHARD'])
  index, count = shard.match(%r{\A(\d+)/(\d+)\z})&.captures&.map(&:to_i)
  abort "MRBBC_PRELUDE_SHARD=#{shard}: want I/N with 1 <= I <= N" unless index && index.between?(1, count)
  programs = programs.each_slice(count).filter_map { |slice| slice[index - 1] }
  abort "MRBBC_PRELUDE_SHARD=#{shard}: no program" if programs.empty?
end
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
