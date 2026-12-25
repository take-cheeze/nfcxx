#!/usr/bin/env ruby
# frozen_string_literal: true

# A closed program runs its files one after another in the order their loads ended, so a file that requires another one after code
# of its own is written as parts around it (scripts/discourse-world-sources.rb --split-requires, read by mrbc_rb --mruby41 as
# FILE#L<first>-<last>). tests/mrbbc/split_requires, compiled from such a list, prints what CRuby prints.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_split_requires.rb
require 'json'
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'
require_relative '../../scripts/discourse-world-sources'

root = File.expand_path('../..', __dir__)
dir = File.join(root, 'tests/mrbbc/split_requires')
main = File.join(dir, 'main.rb')
expected, err, st = Open3.capture3(RbConfig.ruby, main)
raise "reference: #{err}" unless st.success?

# the files in the order their loads began, with the place that loaded each, and in the order they ended
record = <<~RUBY
  require #{File.join(root, 'tools/world/discover').dump}
  events = []
  WorldDiscovery.traces(events).each(&:enable)
  load ARGV[0]
  began = events.select { |e| e['kind'] == 'file' && e['path'].start_with?(#{dir.dump}) }
  $stderr.puts JSON.generate([began, ($LOADED_FEATURES + [ARGV[0]]).select { |f| f.start_with?(#{dir.dump}) }])
RUBY
_, err, st = Open3.capture3(RbConfig.ruby, '-e', record, main)
raise "record: #{err}" unless st.success?
began, ended = JSON.parse(err.lines.last)
within = began.to_h { |e| [e['path'], e['within']&.values_at('path', 'lines')] }.compact
parts = DiscourseWorldSources.split_requires(ended, began.each_with_index.to_h { |e, i| [e['path'], i] }, within)
names = parts.map { |f| f.delete_prefix("#{dir}/") }
want = %w[main.rb#L1-4 errors.rb#L1-8 errors_more.rb errors.rb#L9-10 parser.rb#L1-11 parser_default.rb parser.rb#L12-24 independent.rb shared_locals.rb
          visibility.rb#L1-3 independent_too.rb visibility.rb#L4-8 autoloads.rb#L1-13 autoloads_late.rb autoloads.rb#L14-16 leaves_early.rb stays.rb main.rb#L5-21]
raise "parts: #{names}, want #{want}" unless names == want

checks = 1
Dir.mktmpdir('mrbbc-split') do |tmp|
  missing = File.join(tmp, 'missing.rb')
  File.write(missing, "MRBBC_MISSING_FEATURES = [\"definitely_not_installed_feature_x\"].freeze\n")
  %w[8 4].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [DiscourseWorldSources::PRELUDE, missing, *parts], output: File.join(tmp, "split-#{value}"), value: value)
    out, err, st = Open3.capture3(exe)
    raise "layout=#{value}:\n#{out}#{err}\nwant:\n#{expected}" unless st.success? && err.empty? && out == expected

    checks += 1
  end
end
puts "split requires: #{checks} checks passed"
