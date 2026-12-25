# frozen_string_literal: true

# A method with more code between a jump and its target than a jump's 16 bits hold (aws-sdk-s3's endpoint rules, one method of nested
# ifs; not a loop or a protected region of that size, which stay refused): mrbc_rb --mruby41 sends the jump on through others placed between (relay_jumps). The program runs as CRuby runs it.
#   ruby tests/bc2cpp/mrbbc_far_jumps.rb

require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

lines = ->(ids) { ids.map { |i| "    t << [n, #{i}, n.to_s, \"s#{i}\"] if n == #{i} || n == #{i + 2000}\n" }.join }
program = <<~RUBY
  def far(n, t = [])
    if n >= 0
      return t << :early if n == 5000
  #{lines.call(0...900)}
      i = 0
      while i < 2
        i += 1
        next if n == 7000
        break if n == 8000
        begin
          raise "in the middle" if n == 6000
  #{lines.call(900...1050)}
        rescue => e
          t << e.message
        ensure
          t << :ensured
        end
      end
  #{lines.call(1200...1500)}
      t << i
    else
      t << :negative
    end
    t << :after
  end
  p far(-1), far(3), far(3499), far(3000), far(5000), far(6000), far(7000), far(8000), far(4500)
RUBY
Dir.mktmpdir('mrbbc-far-jumps') do |tmp|
  source = File.join(tmp, 'far.rb')
  File.write(source, program)
  expected, err, st = Open3.capture3(RbConfig.ruby, source)
  raise "reference: #{err}" unless st.success?

  out, err, st = Open3.capture3(ScriptWorldMrbbcBuild.build(sources: [source], output: File.join(tmp, 'far'), value: '8'))
  raise "far jumps:\n#{out}#{err}\nwant:\n#{expected}" unless st.success? && err.empty? && out == expected
end
puts 'far jumps: 1 check passed'
