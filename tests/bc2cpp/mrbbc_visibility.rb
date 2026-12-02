#!/usr/bin/env ruby
# Visibility (tests/mrbbc/visibility): a rescue takes the NoMethodError of a private call with an explicit receiver, and a
# class-body attr_* after `private` is private. Each result and exit status must match CRuby's, through the lowering, for
# the three value layouts and both GC modes.
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
program = File.join(root, 'tests/mrbbc/visibility/program.rb')
entry = File.join(root, 'tests/mrbbc/visibility/entry.rb')
probes = %w[hid secret public]
cases = probes
checks = 0
Dir.mktmpdir('mrbbc-visibility') do |dir|
  reference = File.join(dir, 'reference.rb')
  File.write(reference, File.read(program) + "\n" + File.read(entry))
  expected = cases.map do |name|
    out, _err, status = Open3.capture3({ 'LANG' => 'C.UTF-8', 'LC_ALL' => 'C.UTF-8' }, RbConfig.ruby, reference, name)
    [out.b, status.exitstatus]
  end
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [program, entry], output: File.join(dir, "visibility-#{value}"),
                                      return_status: true, value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |name, index|
        out, _err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, name)
        got = [out.b, status.exitstatus]
        raise "visibility #{name} layout=#{value} GC=#{threshold.inspect}: got #{got.inspect}, CRuby #{expected[index].inspect}" unless got == expected[index]
        checks += 1
      end
    end
  end
end
puts "Visibility: #{cases.size} cases, #{checks} differential checks passed (3 layouts, default/stress GC)"
