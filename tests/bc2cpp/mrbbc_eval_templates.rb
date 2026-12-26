#!/usr/bin/env ruby
# frozen_string_literal: true

# The strings of a recorded boot that a closed world runs without a unit of that very source (scripts/mrbbc-eval-units.rb's TEMPLATES), and
# the unit of a string evaluated in a named class's singleton class. the programs of tests/mrbbc/eval_templates must print what
# CRuby prints, and a string close to the template must still raise NotImplementedError.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_eval_templates.rb
require 'json'
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
prelude = File.join(root, 'tests/mrbbc/runtime/closed_world_prelude.rb')
rows = File.read(File.join(root, 'tests/mrbbc/eval_templates/rows.rb'))
code = rows[/^Shop\.singleton_class\.class_eval\("(.*)"\)$/, 1] or raise 'no string of the singleton class'
# (a method of one string that has a unit, in another place of the string than here, and the others that have none)
title = "def title=(value);  _write_attribute('title', value);end"
views = File.read(File.join(root, 'tests/mrbbc/eval_templates/views.rb')).split(/^__END__\n/).first.scan(/<<~'VIEW'.*?\n(.*?)^ *VIEW$/m)
VIEWS = views.map { |(text)| text.gsub(/^ {4}/, '').sub(/def (\w+)__NAME/) { "def #{$1}" } }
units = {
  'rows' => [{ kind: 'instance_eval', class: 'Shop', anon: 0, code: code, body: code, sclass: true }, { kind: 'template', template: 'row_reader' }],
  'attributes' => [{ kind: 'class_eval', class: nil, anon: nil, code: title, body: title }, { kind: 'template', template: 'attribute_methods' }],
  'views' => [*VIEWS.map { |code| { kind: 'view', class: nil, code: code, body: code } }, { kind: 'template', template: 'view_template' }]
}
checks = 0
Dir.mktmpdir('mrbbc-eval-templates') do |dir|
  units.each do |name, list|
    program = File.join(root, "tests/mrbbc/eval_templates/#{name}.rb")
    expected, err, st = Open3.capture3(RbConfig.ruby, program)
    raise "reference #{name}: #{err}" unless st.success?

    json = File.join(dir, "#{name}.json")
    File.write(json, JSON.generate(list))
    unit_rb = File.join(dir, "#{name}-units.rb")
    _, err, st = Open3.capture3(RbConfig.ruby, File.join(root, 'scripts/mrbbc-eval-units.rb'), 'generate', json, '-o', unit_rb)
    raise "generate #{name}: #{err}" unless st.success?

    %w[8 4].each do |value|
      exe = ScriptWorldMrbbcBuild.build(sources: [prelude, unit_rb, program], output: File.join(dir, "#{name}-#{value}"), value: value)
      [nil, '1'].each do |threshold|
        next if threshold && value == '4' # (the prelude makes a stress run slow: one layout has it)

        { [] => expected, ['x'] => "#{expected}refused\n" }.each do |args, want|
          out, err, st = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, *args)
          raise "#{name} layout=#{value} GC=#{threshold.inspect} #{args}:\n#{out}#{err}\nwant:\n#{want}" unless st.success? && err.empty? && out == want
          checks += 1
        end
      end
    end
  end
end
puts "templates of evaluated strings: #{checks} checks passed"
