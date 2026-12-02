#!/usr/bin/env ruby
# class << self calls on self: attr_reader, attr_writer and attr_accessor of symbols, and private or public with no
# arguments, in a singleton-class body (tests/mrbbc/sclass_calls) compared with CRuby. Each result and exit status must
# match CRuby's, through the lowering, for the three value layouts and both GC modes.
# A private method called from outside is not rescued here: the lowering's rescue does not catch the NoMethodError of a
# visibility check (an ordinary class's private method too), so those probes end uncaught, with status 1 and no output.
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
program = File.join(root, 'tests/mrbbc/sclass_calls/program.rb')
entry = File.join(root, 'tests/mrbbc/sclass_calls/entry.rb')
probes = %w[level name_of tag pair shown hidden secret secret_reader sub redef obj_q obj_pub obj_pv leak]
args = %w[a b]
cases = probes.product(args)
checks = 0
Dir.mktmpdir('mrbbc-sclass-calls') do |dir|
  reference = File.join(dir, 'reference.rb')
  File.write(reference, File.read(program) + "\n" + File.read(entry))
  expected = cases.map do |name, arg|
    out, _err, status = Open3.capture3({ 'LANG' => 'C.UTF-8', 'LC_ALL' => 'C.UTF-8' }, RbConfig.ruby, reference, name, arg)
    [out.b, status.exitstatus]
  end
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [program, entry], output: File.join(dir, "sclass-calls-#{value}"),
                                      return_status: true, value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |(name, arg), index|
        out, _err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, name, arg)
        got = [out.b, status.exitstatus]
        raise "sclass calls #{name} #{arg} layout=#{value} GC=#{threshold.inspect}: got #{got.inspect}, CRuby #{expected[index].inspect}" unless got == expected[index]
        checks += 1
      end
    end
  end
end
puts "class << self calls: #{cases.size} cases, #{checks} differential checks passed (3 layouts, default/stress GC)"
