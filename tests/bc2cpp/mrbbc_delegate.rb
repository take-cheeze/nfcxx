#!/usr/bin/env ruby
# frozen_string_literal: true

# delegate.rb (CRuby's default gem: `class Delegator < BasicObject`, SimpleDelegator, its `include ::Kernel.dup` with the
# class_eval that undefines Kernel's methods) compiled as part of a closed program (docs/notes/discourse-closed-world-audit.md,
# "ActiveRecord as a closed program: BasicObject"). The sources are the closed world prelude, the Ruby installation's own
# delegate.rb and tests/mrbbc/delegate/program.rb (a SimpleDelegator, a subclass of it, and the calls a delegator answers
# itself or forwards); the native program's output must equal CRuby's. DelegateClass is not covered (it needs the public
# instance methods of a core class). MRBBC_LOWER_LENIENT=1: delegate.rb's code the program never runs (clone(freeze:) in
# initialize_clone, Proc#ruby2_keywords, DelegateClass) is lowered as a run-time refusal, as the ActiveSupport boot does.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_delegate.rb
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
delegate = File.join(RbConfig::CONFIG['rubylibdir'], 'delegate.rb')
unless File.exist?(delegate)
  puts "SKIP #{delegate} does not exist"
  exit 0
end
prelude = File.join(root, 'tests/mrbbc/runtime/closed_world_prelude.rb')
program = File.join(root, 'tests/mrbbc/delegate/program.rb')

expected, err, st = Open3.capture3(RbConfig.ruby, program)
raise "reference: #{err}" unless st.success?

checks = 0
Dir.mktmpdir('mrbbc-delegate') do |dir|
  %w[8 4].each do |value|
    ENV['MRBBC_LOWER_LENIENT'] = '1'
    exe = ScriptWorldMrbbcBuild.build(sources: [prelude, delegate, program], output: File.join(dir, "delegate-#{value}"), value: value)
    [nil, '1'].each do |threshold|
      out, err, st = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
      raise "delegate layout=#{value} GC=#{threshold.inspect}:\n#{out}#{err}\nwant:\n#{expected}" unless
        st.success? && err.empty? && out == expected
      checks += 1
    end
  end
end
puts "delegate.rb as a closed program: #{checks} checks passed (2 layouts, default/stress GC)"
