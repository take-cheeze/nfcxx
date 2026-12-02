#!/usr/bin/env ruby
# Method-level ensure (a protected region of mrb_lower.cpp, the handler of a type-1 catch): the fixtures in tests/mrbbc/ensure
# compared with CRuby. Each result (stdout, including the clause trail in $log) and exit status must match CRuby's: a body
# that completes, a return out of the body, an error that propagates (status 1), a caller that rescues it, and a return in
# the clause itself, which overrides the body's return.
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
program = File.join(root, 'tests/mrbbc/ensure/program.rb')
entry = File.join(root, 'tests/mrbbc/ensure/entry.rb')
methods = %w[body_value ret_in_body raise_in_body clause_return caught]
args = [nil, 'ok', 'x', 'err']
cases = methods.product(args).map { |name, arg| [name, arg.nil? ? '~' : arg] }
checks = 0
Dir.mktmpdir('mrbbc-ensure') do |dir|
  reference = File.join(dir, 'reference.rb')
  File.write(reference, File.read(program) + "\n" + File.read(entry))
  expected = cases.map do |args|
    out, _err, status = Open3.capture3({ 'LANG' => 'C.UTF-8', 'LC_ALL' => 'C.UTF-8' }, RbConfig.ruby, reference, *args)
    [out.b, status.exitstatus]
  end
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [program, entry], output: File.join(dir, "ensure-#{value}"),
                                      return_status: true, value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |args, index|
        out, _err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, *args)
        got = [out.b, status.exitstatus]
        raise "ensure #{args.inspect} layout=#{value} GC=#{threshold.inspect}: got #{got.inspect}, CRuby #{expected[index].inspect}" unless got == expected[index]
        checks += 1
      end
    end
  end
end
puts "Method-level ensure: #{cases.size} cases, #{checks} differential checks passed (3 layouts, default/stress GC)"
