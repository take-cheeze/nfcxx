# frozen_string_literal: true

# A Hash literal of thousands of pairs (the UTS #46 table of an IDNA gem, in a whole Gemfile's program): mrbc_rb --mruby41 gives
# each key and value a register, and a table of every register's type fact at every instruction took gigabytes. The lowering
# runs in a bounded address space, and the program runs as CRuby runs it.
#   ruby tests/bc2cpp/mrbbc_large_literal.rb

require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

LIMIT = 2 << 30
root = File.expand_path('../..', __dir__)
rows = (0...6700).map { |i| "  #{i * 3} => #{i % 5 == 0 ? "[#{i}, #{i + 1}]" : i + 40_000}," }.join("\n")
program = <<~RUBY
  TABLE = {
  #{rows}
  }
  p TABLE.size, TABLE[0], TABLE[3], TABLE[384], TABLE[20_097], TABLE[1], TABLE.keys.sum, TABLE.values.count { |v| v.is_a?(Array) }
RUBY
Dir.mktmpdir('mrbbc-large-literal') do |tmp|
  source = File.join(tmp, 'table.rb')
  File.write(source, program)
  expected, err, st = Open3.capture3(RbConfig.ruby, source)
  raise "reference: #{err}" unless st.success?

  code = File.join(tmp, 'table.mrb')
  out, st = Open3.capture2e(RbConfig.ruby, File.join(root, 'bc2cpp/tools/mrbc_rb/bin/mrbc_rb'), '--mruby41', '-g', '-o', code, source)
  raise "mrbc_rb: #{out}" unless st.success?

  _, err, st = Open3.capture3(File.join(root, 'build/mrbbc/mrbbc_lower'), '--value=8', '--compact', code, rlimit_as: LIMIT)
  raise "the lowering in #{LIMIT >> 20} MB: #{err}" unless st.success?

  out, err, st = Open3.capture3(ScriptWorldMrbbcBuild.build(sources: [source], output: File.join(tmp, 'table'), value: '8'))
  raise "large literal:\n#{out}#{err}\nwant:\n#{expected}" unless st.success? && err.empty? && out == expected
end
puts 'large literal: 2 checks passed'
