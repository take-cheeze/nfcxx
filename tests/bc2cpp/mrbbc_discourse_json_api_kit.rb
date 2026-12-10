#!/usr/bin/env ruby
# Pinned Discourse lib/json_api_kit: the Name kinds (Field, Filter, Sort, Anchor, Relationship, Member, Type and the
# ResourceScope mixin, Data classes with blocks) and the VersionChange declarations, name changes, converters and existing
# values (tests/mrbbc/discourse/upstream/json_api_kit, checked against manifest.json), 26 files compiled whole and unchanged
# through mrbbc, in load order. The ActiveSupport methods they call (many?, sole, try, deep_dup, pluralize) come from
# json_api_kit_fixtures.rb, blank?/present? from active_support_prelude.rb. The CRuby reference loads the same files, and it
# must be Ruby 3.4 or newer: the files use `it`. Each group runs in three value layouts with default and stress GC and must
# match CRuby byte for byte.
#
# Left out: version_change.rb (ApiVersion, Timeline and Rails' delegate), declarations.rb and the default sort and removed
# filter and sort changes (the request and adapter layers).
#
#   bundle exec ruby tests/bc2cpp/mrbbc_discourse_json_api_kit.rb
require 'digest'
require 'json'
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

abort "the CRuby reference must be Ruby 3.4 or newer (`it`), not #{RUBY_VERSION}" if Gem::Version.new(RUBY_VERSION) < Gem::Version.new('3.4')

root = File.expand_path('../..', __dir__)
fixtures = File.join(root, 'tests/mrbbc/discourse')
upstream = File.join(fixtures, 'upstream')
manifest = JSON.parse(File.read(File.join(upstream, 'manifest.json')))
raise 'Discourse fixture pin is stale' unless manifest.fetch('pin') == File.read(File.join(root, 'worlds/discourse/PIN')).strip

names = %w[
  name.rb name/resource_scope.rb name/field.rb
  name/filter.rb name/member.rb name/relationship.rb
  name/sort.rb name/anchor.rb name/type.rb
  existing_values.rb existing_values/previous.rb version_change/name_changes.rb
  version_change/pass_through.rb version_change/rename.rb version_change/merge.rb
  version_change/split.rb version_change/type_rename.rb version_change/transformations.rb
  version_change/type_renames.rb version_change/converter.rb version_change/converter/tuple.rb
  version_change/declaration.rb version_change/declaration/renamed_name.rb version_change/declaration/renamed_attribute.rb
  version_change/declaration/merged_attributes.rb version_change/declaration/split_attribute.rb
].map { |name| "json_api_kit/#{name}" }
files = names.map do |name|
  path = File.join(upstream, name)
  raise "#{name} snapshot changed" unless Digest::SHA256.file(path).hexdigest == manifest.fetch('files').fetch(name)
  if ENV['DISCOURSE_CHECKOUT']
    actual = File.join(ENV.fetch('DISCOURSE_CHECKOUT'), 'lib', name)
    raise "upstream differs: #{name}" unless File.binread(actual) == File.binread(path)
  end
  path
end
sources = [File.join(fixtures, 'active_support_prelude.rb'), File.join(fixtures, 'json_api_kit_fixtures.rb'), *files]
entry = File.join(fixtures, 'json_api_kit_entry.rb')
groups = %w[names declare changes convert existing]

checks = 0
Dir.mktmpdir('mrbbc-discourse-json-api-kit') do |dir|
  ref = File.join(dir, 'reference.rb')
  File.write(ref, "#{sources.map { |p| "require #{p.inspect}" }.join("\n")}\n#{File.read(entry)}")
  expected = groups.map do |group|
    out, err, status = Open3.capture3({ 'LANG' => 'C.UTF-8' }, RbConfig.ruby, ref, group)
    raise "reference failed for #{group}: #{err}" unless status.success? && err.empty?
    raise "reference printed nothing for #{group}" if out.empty?

    out.b
  end

  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [*sources, entry], output: File.join(dir, "json-api-kit-#{value}"), value: value)
    [nil, '1'].each do |threshold|
      groups.each_with_index do |group, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, group)
        raise "json_api_kit #{group} layout=#{value} GC=#{threshold.inspect}:\n#{out.b}#{err}\nwant:\n#{expected[index]}" unless
          status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
  end
end
puts "Discourse JsonApiKit names and version changes: #{groups.size} groups, #{checks} checks passed " \
     "(#{names.size} whole files, 3 layouts, default/stress GC)"
