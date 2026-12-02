#!/usr/bin/env ruby
# Block-level rescue and ensure: the fixtures in tests/mrbbc/block_rescue (a begin/rescue or begin/ensure in a block's body)
# compared with CRuby. Each result (stdout, including the clause trail in $log) and exit status must match CRuby's: a rescued
# error in a block, a block's ensure on a normal exit and on an error (which escapes the block, status 1), a block that
# returns normally after a rescue, and returns and breaks out of a block through a rescue or an ensure.
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
program = File.join(root, 'tests/mrbbc/block_rescue/program.rb')
entry = File.join(root, 'tests/mrbbc/block_rescue/entry.rb')
methods = %w[rescued_in_block ensure_in_block returns_after_rescue caught return_in_block return_through_ensure nested_return
             break_ensure break_rescue nested_return_rescue raise_in_clause clause_return_overrides reraise_in_block]
args = [nil, 'ok', 'err', 'ret', 'brk']
cases = methods.product(args).map { |name, arg| [name, arg.nil? ? '~' : arg] }
checks = 0
Dir.mktmpdir('mrbbc-block-rescue') do |dir|
  reference = File.join(dir, 'reference.rb')
  File.write(reference, File.read(program) + "\n" + File.read(entry))
  expected = cases.map do |args|
    out, _err, status = Open3.capture3({ 'LANG' => 'C.UTF-8', 'LC_ALL' => 'C.UTF-8' }, RbConfig.ruby, reference, *args)
    [out.b, status.exitstatus]
  end
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [program, entry], output: File.join(dir, "block-rescue-#{value}"),
                                      return_status: true, value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |args, index|
        out, _err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, *args)
        got = [out.b, status.exitstatus]
        raise "block rescue #{args.inspect} layout=#{value} GC=#{threshold.inspect}: got #{got.inspect}, CRuby #{expected[index].inspect}" unless got == expected[index]
        checks += 1
      end
    end
  end
end
puts "Block-level rescue and ensure: #{cases.size} cases, #{checks} differential checks passed (3 layouts, default/stress GC)"
