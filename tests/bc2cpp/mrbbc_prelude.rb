#!/usr/bin/env ruby
# frozen_string_literal: true

# The closed world prelude's stand-ins for core methods (tests/mrbbc/runtime/closed_world_prelude.rb): each program of
# tests/mrbbc/prelude compiled after the prelude prints what CRuby prints without it, in two layouts, with default and stress GC.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_prelude.rb
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
prelude = File.join(root, 'tests/mrbbc/runtime/closed_world_prelude.rb')
checks = 0
Dir.mktmpdir('mrbbc-prelude') do |dir|
  Dir[File.join(root, 'tests/mrbbc/prelude/*.rb')].sort.each do |program|
    name = File.basename(program, '.rb')
    # (without Bundler, whose own thread variables a program run under it sees)
    expected, err, st = Open3.capture3({ 'RUBYOPT' => nil, 'RUBYLIB' => nil }, RbConfig.ruby, '--disable-gems', program)
    raise "reference #{name}: #{err}" unless st.success?

    # `# with: FILE`: another source of the runtime's directory after the prelude
    with = File.read(program).scan(/^# with: (\S+)$/).flatten.map { |file| File.join(File.dirname(prelude), file) }
    %w[8 4].each do |value|
      exe = ScriptWorldMrbbcBuild.build(sources: [prelude, *with, program], output: File.join(dir, "#{name}-#{value}"), value: value)
      [nil, '1'].each do |threshold|
        out, err, st = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
        raise "#{name} layout=#{value} GC=#{threshold.inspect}:\n#{out}#{err}\nwant:\n#{expected}" unless
          st.success? && err.empty? && out == expected
        checks += 1
      end
    end
  end
end
puts "closed world prelude: #{checks} checks passed (2 layouts, default/stress GC)"
