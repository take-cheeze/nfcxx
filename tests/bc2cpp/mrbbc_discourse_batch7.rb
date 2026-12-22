#!/usr/bin/env ruby
# Pinned Discourse lib/json_api_kit/adapters/active_record pagination/paginator.rb, paginator/forwards.rb, paginator/backwards.rb,
# empty_page.rb, around.rb, row.rb, order/position.rb, page/window.rb, page/per_owner.rb, page/requested/{after,before,first,around}.rb
# and query/collection.rb (tests/mrbbc/discourse/upstream, checked against manifest.json), compiled whole and unchanged through
# mrbbc. What they call outside themselves (the Adapter and Query bases, Page::Requested, Cursor, an Order and a Window over a plain
# Array, PagePerOwner, limits and anchors) comes from batch7_fixtures.rb. Each group runs in three value layouts with default and
# stress GC and must match CRuby byte for byte.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_discourse_batch7.rb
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
  pagination/paginator.rb pagination/paginator/forwards.rb pagination/paginator/backwards.rb pagination/empty_page.rb
  pagination/around.rb pagination/row.rb pagination/order/position.rb page/window.rb page/per_owner.rb page/requested/after.rb
  page/requested/before.rb page/requested/first.rb page/requested/around.rb query/collection.rb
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
# batch7_fixtures.rb goes first so that the Base class and the modules exist before the files reopen them.
sources = [File.join(fixtures, 'active_support_prelude.rb'), File.join(fixtures, 'batch7_fixtures.rb'), *files]
entry = File.join(fixtures, 'batch7_entry.rb')
groups = %w[paginator around requested window query]

checks = 0
Dir.mktmpdir('mrbbc-discourse-batch7') do |dir|
  ref = File.join(dir, 'reference.rb')
  File.write(ref, "#{sources.map { |p| "require #{p.inspect}" }.join("\n")}\n#{File.read(entry)}")
  expected = groups.map do |group|
    out, err, status = Open3.capture3({ 'LANG' => 'C.UTF-8' }, RbConfig.ruby, ref, group)
    raise "reference failed for #{group}: #{err}" unless status.success? && err.empty?
    raise "reference printed nothing for #{group}" if out.empty?

    out.b
  end

  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [*sources, entry], output: File.join(dir, "batch7-#{value}"), value: value)
    [nil, '1'].each do |threshold|
      groups.each_with_index do |group, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, group)
        raise "batch7 #{group} layout=#{value} GC=#{threshold.inspect}:\n#{out.b}#{err}\nwant:\n#{expected[index]}" unless
          status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
  end
end
puts "Discourse adapter Paginator, Around, Row, Position, Window, PerOwner, Requested and Collection: " \
     "#{groups.size} groups, #{checks} checks passed (#{names.size} whole files, 3 layouts, default/stress GC)"
