#!/usr/bin/env ruby
# frozen_string_literal: true

# Class-scope string eval from compiled units (scripts/mrbbc-eval-units.rb, mrbc runtime: mrbbc_eval_string). Each program of
# tests/mrbbc/eval_units runs under CRuby with the discovery hook, which records the sources its class_eval and module_eval of
# a String evaluated, and again with `discover --interp` (no CRuby: nfcast-rb runs the program, a string without a unit is
# recorded and answers nil, and rounds repeat until a run finds no new string: chain.rb's strings each need the one before). The
# two discoveries must find the same units where CRuby can run the program (not anon.rb: CRuby has no key for an anonymous class).
# The units are compiled before the program, and the native build's output must equal CRuby's, in three value layouts with
# default and stress GC. miss.rb also calls class_eval with a source the run never saw (given an argument,
# which the native build cannot know to be a different source): the native run raises NotImplementedError.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_eval_units.rb
require 'json'
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
dir_programs = File.join(root, 'tests/mrbbc/eval_units')
tool = File.join(root, 'scripts/mrbbc-eval-units.rb')

checks = 0
Dir.mktmpdir('mrbbc-eval-units') do |dir|
  Dir[File.join(dir_programs, '*.rb')].sort.each do |program|
    name = File.basename(program, '.rb')
    units = File.join(dir, "#{name}.json")
    unit_rb = File.join(dir, "#{name}_units.rb")
    # discovery in nfcast-rb: the units the native build uses (it finds anon.rb's, and what instance_eval of a class defines)
    _, err, st = Open3.capture3(RbConfig.ruby, tool, 'discover', '--interp', program, '-o', units)
    raise "discover --interp #{name}: #{err}" unless st.success?
    unless name == 'anon'
      cruby = File.join(dir, "#{name}-cruby.json")
      _, err, st = Open3.capture3(RbConfig.ruby, tool, 'discover', program, '-o', cruby)
      raise "discover #{name}: #{err}" unless st.success?
      key = ->(file) { JSON.parse(File.read(file)).map { |u| [u['kind'], u['class'], u['code']] }.sort }
      raise "#{name}: the discoveries differ:\n#{key.(units).inspect}\n#{key.(cruby).inspect}" unless key.(units) == key.(cruby)
      checks += 1
    end
    _, err, st = Open3.capture3(RbConfig.ruby, tool, 'generate', units, '-o', unit_rb)
    raise "generate #{name}: #{err}" unless st.success?

    # the CRuby reference runs the program with no argument; miss.rb's native run gets one more (the unseen source)
    expected = Open3.capture3(RbConfig.ruby, program)
    raise "reference #{name}: #{expected[1]}" unless expected[2].success?

    %w[8 4 16].each do |value|
      exe = ScriptWorldMrbbcBuild.build(sources: [unit_rb, program], output: File.join(dir, "#{name}-#{value}"), value: value)
      [nil, '1'].each do |threshold|
        out, err, st = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
        raise "#{name} layout=#{value} GC=#{threshold.inspect}:\n#{out}#{err}\nwant:\n#{expected[0]}" unless
          st.success? && err.empty? && out == expected[0]
        checks += 1
      end
    end

    next unless name == 'miss'

    exe = ScriptWorldMrbbcBuild.build(sources: [unit_rb, program], output: File.join(dir, 'miss-arg'), value: '8')
    out, err, st = Open3.capture3(exe, 'unseen')
    raise "miss with an unseen source: #{out}#{err}" unless st.success? && out == "known\nNotImplementedError\n"
    checks += 1
  end

  # a SOURCES LIST (a .txt, the closed world prelude first, the program last) is a program too: both discoveries find the
  # program's units (the CRuby one runs only the last file: CRuby's core needs no prelude), and the build compiles the list
  prelude = File.join(root, 'tests/mrbbc/runtime/closed_world_prelude.rb')
  program = File.join(dir_programs, 'accessors.rb')
  list = File.join(dir, 'list.txt')
  File.write(list, "#{prelude}\n#{program}\n")
  plain = File.join(dir, 'accessors-plain.json')
  _, err, st = Open3.capture3(RbConfig.ruby, tool, 'discover', '--interp', program, '-o', plain)
  raise "discover --interp accessors: #{err}" unless st.success?
  %w[--interp].push(nil).each do |mode|
    out = File.join(dir, "list-#{mode || 'cruby'}.json")
    _, err, st = Open3.capture3(RbConfig.ruby, tool, 'discover', *mode, list, '-o', out)
    raise "discover #{mode} of a sources list: #{err}" unless st.success?
    key = ->(file) { JSON.parse(File.read(file)).map { |u| [u['kind'], u['class'], u['code']] }.sort }
    raise "a sources list's units differ (#{mode || 'cruby'})" unless key.(out) == key.(plain)
    checks += 1
  end
  list_rb = File.join(dir, 'list_units.rb')
  _, err, st = Open3.capture3(RbConfig.ruby, tool, 'generate', plain, '-o', list_rb)
  raise "generate: #{err}" unless st.success?
  exe = ScriptWorldMrbbcBuild.build(sources: [list_rb, prelude, program], output: File.join(dir, 'accessors-list'))
  out, err, st = Open3.capture3(exe)
  expected = Open3.capture3(RbConfig.ruby, program)
  raise "the prelude and the program: #{out}#{err}" unless st.success? && out == expected[0]
  checks += 1
end
puts "class_eval of a String from compiled units: #{checks} checks passed (accessors, nested, miss, chain, singleton, anon; 3 layouts, default/stress GC)"
