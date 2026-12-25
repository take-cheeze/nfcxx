#!/usr/bin/env ruby
# frozen_string_literal: true

# forwardable.rb makes each delegator of `eval("proc do def NAME(...) ... end end")`. The strings a CRuby run evaluates are units of
# the closed program (scripts/mrbbc-eval-units.rb, kind "eval"), looked up by their source, or without the line of the warning, which
# has the caller's path and line: tests/mrbbc/forwardable/program.rb prints what CRuby prints, also with the units of the same program
# in another directory, and a delegator without a unit raises NotImplementedError.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_forwardable.rb
require 'fileutils'
require 'json'
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
prelude = File.join(root, 'tests/mrbbc/runtime/closed_world_prelude.rb')
program = File.join(root, 'tests/mrbbc/forwardable/program.rb')
library = File.join(RbConfig::CONFIG['rubylibdir'], 'forwardable.rb')
expected, err, st = Open3.capture3(RbConfig.ruby, program)
raise "reference: #{err}" unless st.success?

# the strings forwardable.rb evaluates in a run of the file
record = <<~'RUBY'
  codes = []
  TracePoint.new(:script_compiled) { |e| codes << e.eval_script if e.eval_script && e.path.end_with?('/forwardable.rb') }.enable
  load ARGV[0]
  require 'json'
  $stderr.puts JSON.generate(codes)
RUBY

# (the delegators' names and receivers are any method's: the switch the world is built with)
ENV['MRBBC_LOWER_UNKNOWN_SENDS'] = '1'

checks = 0
Dir.mktmpdir('mrbbc-forwardable') do |dir|
  moved = File.join(dir, 'moved.rb')
  FileUtils.cp(program, moved)
  build = lambda do |name, recorded, value, sources|
    _, err, st = Open3.capture3(RbConfig.ruby, '-e', record, recorded)
    raise "record: #{err}" unless st.success?

    units = JSON.parse(err.lines.last).uniq.map { |code| { 'kind' => 'eval', 'class' => nil, 'code' => code, 'body' => code } }
    raise 'no strings recorded' if units.empty?

    json = File.join(dir, "#{name}.json")
    File.write(json, JSON.generate(units))
    _, err, st = Open3.capture3(RbConfig.ruby, File.join(root, 'scripts/mrbbc-eval-units.rb'), 'generate', json, '-o', "#{json}.rb")
    raise "generate: #{err}" unless st.success?

    ScriptWorldMrbbcBuild.build(sources: [prelude, "#{json}.rb", library, *sources], output: File.join(dir, name), value: value)
  end
  [['own', program, '8'], ['own4', program, '4'], ['moved', moved, '8']].each do |name, recorded, value|
    exe = build.call(name, recorded, value, [program])
    [nil, '1'].each do |threshold|
      out, err, st = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
      raise "#{name} GC=#{threshold.inspect}:\n#{out}#{err}\nwant:\n#{expected}" unless st.success? && err.empty? && out == expected

      checks += 1
    end
  end
  other = File.join(dir, 'other.rb')
  File.write(other, "class Other\n  extend Forwardable\n  def_delegator :@items, :zork, :unseen\nend\n")
  _, err, st = Open3.capture3(build.call('other', program, '8', [program, other]))
  raise "a delegator without a unit: #{err}" unless !st.success? && err.include?('eval of a String is not supported') && err.include?('NotImplementedError')

  checks += 1
end
puts "forwardable: #{checks} checks passed"
