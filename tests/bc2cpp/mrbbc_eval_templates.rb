#!/usr/bin/env ruby
# frozen_string_literal: true

# The strings of a recorded boot that a closed world runs without a unit of that very source (scripts/mrbbc-eval-units.rb's ROW_READER), and
# the unit of a string evaluated in a named class's singleton class. tests/mrbbc/eval_templates/rows.rb must print what CRuby
# prints, and a string close to the template must still raise NotImplementedError.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_eval_templates.rb
require 'json'
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
program = File.join(root, 'tests/mrbbc/eval_templates/rows.rb')
prelude = File.join(root, 'tests/mrbbc/runtime/closed_world_prelude.rb')
expected, err, st = Open3.capture3(RbConfig.ruby, program)
raise "reference: #{err}" unless st.success?

code = File.read(program)[/^Shop\.singleton_class\.class_eval\("(.*)"\)$/, 1] or raise 'no string of the singleton class'
checks = 0
Dir.mktmpdir('mrbbc-eval-templates') do |dir|
  units = File.join(dir, 'units.json')
  File.write(units, JSON.generate([{ kind: 'instance_eval', class: 'Shop', anon: 0, code: code, body: code, sclass: true },
                                   { kind: 'template', template: 'row_reader' }]))
  unit_rb = File.join(dir, 'units.rb')
  _, err, st = Open3.capture3(RbConfig.ruby, File.join(root, 'scripts/mrbbc-eval-units.rb'), 'generate', units, '-o', unit_rb)
  raise "generate: #{err}" unless st.success?

  %w[8 4].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [prelude, unit_rb, program], output: File.join(dir, "rows-#{value}"), value: value)
    [nil, '1'].each do |threshold|
      next if threshold && value == '4' # (the prelude makes a stress run slow: one layout has it)

      { [] => expected, ['x'] => "#{expected}refused\n" }.each do |args, want|
        out, err, st = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, *args)
        raise "layout=#{value} GC=#{threshold.inspect} #{args}:\n#{out}#{err}\nwant:\n#{want}" unless st.success? && err.empty? && out == want
        checks += 1
      end
    end
  end
end
puts "templates of evaluated strings: #{checks} checks passed"
