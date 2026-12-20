#!/usr/bin/env ruby
# frozen_string_literal: true

# scripts/mrbbc-gem-sources.rb records the features a require of the CRuby run could not load and writes them as the program's
# constant MRBBC_MISSING_FEATURES; the closed program's require raises LoadError for them, as CRuby did, so a gem's optional
# `require 'native_ext'` takes its fallback (concurrent-ruby's AtomicReferenceImplementation). The program's output must equal
# CRuby's.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_missing_features.rb
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
program = File.join(root, 'tests/mrbbc/missing_features/program.rb')
expected, err, st = Open3.capture3(RbConfig.ruby, program)
raise "reference: #{err}" unless st.success?

Dir.mktmpdir('mrbbc-missing') do |dir|
  list = File.join(dir, 'sources.txt')
  _, err, st = Open3.capture3(RbConfig.ruby, File.join(root, 'scripts/mrbbc-gem-sources.rb'), program, '-o', list)
  raise "gem-sources: #{err}" unless st.success?
  sources = File.readlines(list, chomp: true)
  missing = sources.find { |path| path.end_with?('.missing_features.rb') }
  raise "no MRBBC_MISSING_FEATURES file in #{sources}" unless missing && File.read(missing).include?('definitely_not_installed_feature_x')
  ENV['MRBBC_LOWER_LENIENT'] = '1'  # (rubygems/version.rb's YAML coder methods are not lowered, and the program never runs them)
  exe = ScriptWorldMrbbcBuild.build(sources: sources, output: File.join(dir, 'missing'), value: '8')
  out, err, st = Open3.capture3(exe)
  raise "missing features:\n#{out}#{err}\nwant:\n#{expected}" unless st.success? && err.empty? && out == expected
end
puts 'MRBBC_MISSING_FEATURES: 1 check passed'
