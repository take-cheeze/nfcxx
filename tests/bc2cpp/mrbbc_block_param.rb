#!/usr/bin/env ruby
# &b block parameters called with b.call (tests/mrbbc/block_param): each result and exit status must match CRuby's, through the
# lowering, for the three value layouts and both GC modes. A nil block (none given) is NoMethodError, as CRuby's.
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
program = File.join(root, 'tests/mrbbc/block_param/program.rb')
entry = File.join(root, 'tests/mrbbc/block_param/entry.rb')
cases = [%w[one inc], %w[nested inc], %w[pair pair], %w[rescued inc], %w[one none], %w[rescued none]]
checks = 0
Dir.mktmpdir('mrbbc-block-param') do |dir|
  reference = File.join(dir, 'reference.rb')
  File.write(reference, File.read(program) + "\n" + File.read(entry))
  expected = cases.map do |name, sel|
    out, _err, status = Open3.capture3({ 'LANG' => 'C.UTF-8', 'LC_ALL' => 'C.UTF-8' }, RbConfig.ruby, reference, name, sel)
    [out.b, status.exitstatus]
  end
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [program, entry], output: File.join(dir, "block-param-#{value}"),
                                      return_status: true, value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |(name, sel), index|
        out, _err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, name, sel)
        got = [out.b, status.exitstatus]
        raise "block_param #{name} #{sel} layout=#{value} GC=#{threshold.inspect}: got #{got.inspect}, CRuby #{expected[index].inspect}" unless got == expected[index]
        checks += 1
      end
    end
  end
end
puts "&b block parameters: #{cases.size} cases, #{checks} differential checks passed (3 layouts, default/stress GC)"
