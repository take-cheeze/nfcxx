#!/usr/bin/env ruby
# Pinned Discourse lib/json_api_kit/adapters/active_record/pagination/direction.rb, direction/ascending.rb, direction/descending.rb,
# nulls.rb, nulls/first.rb, nulls/last.rb, and nulls/undeclared.rb (tests/mrbbc/discourse/upstream,
# checked against manifest.json), compiled whole and unchanged through mrbbc. Only the Adapter base class comes from
# batch5_fixtures.rb. Each group runs in three value layouts with default and stress GC and must match CRuby byte for byte (columns.rb and columns/all.rb use `it`: they need a Ruby 3.4
# reference and are not here).
#
#   bundle exec ruby tests/bc2cpp/mrbbc_discourse_batch5.rb
require 'digest'
require 'fileutils'
require 'json'
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
fixtures = File.join(root, 'tests/mrbbc/discourse')
upstream = File.join(fixtures, 'upstream')
manifest = JSON.parse(File.read(File.join(upstream, 'manifest.json')))
raise 'Discourse fixture pin is stale' unless manifest.fetch('pin') == File.read(File.join(root, 'worlds/discourse/PIN')).strip

base = 'json_api_kit/adapters/active_record'
names = %w[
  pagination/direction.rb pagination/direction/ascending.rb pagination/direction/descending.rb pagination/nulls.rb
  pagination/nulls/first.rb pagination/nulls/last.rb pagination/nulls/undeclared.rb
].map { |name| "#{base}/#{name}" }
files = names.map do |name|
  path = File.join(upstream, name)
  raise "#{name} snapshot changed" unless Digest::SHA256.file(path).hexdigest == manifest.fetch('files').fetch(name)
  if ENV['DISCOURSE_CHECKOUT']
    actual = File.join(ENV.fetch('DISCOURSE_CHECKOUT'), 'lib', name)
    raise "upstream differs: #{name}" unless File.binread(actual) == File.binread(path)
  end
  path
end
# batch5_fixtures.rb goes first so that the Base class and the modules exist before the files reopen them.
sources = [File.join(fixtures, 'active_support_prelude.rb'), File.join(fixtures, 'batch5_fixtures.rb'), *files]
entry = File.join(fixtures, 'batch5_entry.rb')
groups = %w[direction nulls]

checks = 0
Dir.mktmpdir('mrbbc-discourse-batch5') do |dir|
  ref = File.join(dir, 'reference.rb')
  File.write(ref, "#{sources.map { |p| "require #{p.inspect}" }.join("\n")}\n#{File.read(entry)}")
  expected = groups.map do |group|
    out, err, status = Open3.capture3({ 'LANG' => 'C.UTF-8' }, RbConfig.ruby, ref, group)
    raise "reference failed for #{group}: #{err}" unless status.success? && err.empty?
    raise "reference printed nothing for #{group}" if out.empty?

    out.b
  end

  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [*sources, entry], output: File.join(dir, "batch5-#{value}"), value: value)
    [nil, '1'].each do |threshold|
      groups.each_with_index do |group, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, group)
        raise "batch5 #{group} layout=#{value} GC=#{threshold.inspect}:\n#{out.b}#{err}\nwant:\n#{expected[index]}" unless
          status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
  end
end
puts "Discourse pagination Direction and Nulls: " \
     "#{groups.size} groups, #{checks} checks passed (#{names.size} whole files, 3 layouts, default/stress GC)"
