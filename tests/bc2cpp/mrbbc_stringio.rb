#!/usr/bin/env ruby
# frozen_string_literal: true

# The closed-world prelude's StringIO (tests/mrbbc/runtime/closed_world_prelude.rb) against CRuby's: the program
# tests/mrbbc/stringio/program.rb built with the prelude must print what CRuby prints.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_stringio.rb
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
prelude = File.join(root, 'tests/mrbbc/runtime/closed_world_prelude.rb')
program = File.join(root, 'tests/mrbbc/stringio/program.rb')
expected, err, st = Open3.capture3(RbConfig.ruby, program)
raise "reference: #{err}" unless st.success?

checks = 0
Dir.mktmpdir('mrbbc-stringio') do |dir|
  %w[8 4].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [prelude, program], output: File.join(dir, "stringio-#{value}"), value: value)
    out, err, st = Open3.capture3(exe)
    raise "stringio layout=#{value}:\n#{out}#{err}\nwant:\n#{expected}" unless st.success? && err.empty? && out == expected
    checks += 1
  end
end
puts "StringIO of the closed-world prelude: #{checks} checks passed (2 layouts)"
