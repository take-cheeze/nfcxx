#!/usr/bin/env ruby
# 20 more pinned Discourse lib/json_api_kit files (tests/mrbbc/discourse/upstream, checked against manifest.json), compiled
# whole and unchanged through mrbbc: the error classes (Error, BadRequest, NotAcceptable, UnsupportedMediaType, Forbidden,
# InternalServerError, NotFound, Request::Invalid), Request::ParameterName, Request::Fieldsets and Fieldset, Anchoring,
# Linkage, RelationshipPaths::Step, Pagination::Profile, VersionChange::RemovedFilters and RemovedSorts,
# Declarations::Readable, RecordUrl and Urls. What they call outside themselves (Request::LIST, MediaType, Readable's
# PerRecord and PerUser, Url, String#dasherize) comes from json_api_kit_more_fixtures.rb, and presence from
# active_support_prelude.rb. The CRuby reference (Ruby 3.4 or later: the files use `it`) loads the same files. Each group
# runs in three value layouts with default and stress GC and must match CRuby byte for byte.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_discourse_json_api_kit_more.rb
require 'digest'
require 'json'
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

abort 'mrbbc_discourse_json_api_kit_more.rb needs Ruby 3.4 or later (the files use it)' if RUBY_VERSION < '3.4'

root = File.expand_path('../..', __dir__)
fixtures = File.join(root, 'tests/mrbbc/discourse')
upstream = File.join(fixtures, 'upstream')
manifest = JSON.parse(File.read(File.join(upstream, 'manifest.json')))
raise 'Discourse fixture pin is stale' unless manifest.fetch('pin') == File.read(File.join(root, 'worlds/discourse/PIN')).strip

names = %w[
  json_api_kit/error.rb json_api_kit/bad_request.rb json_api_kit/not_acceptable.rb
  json_api_kit/unsupported_media_type.rb json_api_kit/forbidden.rb json_api_kit/internal_server_error.rb
  json_api_kit/not_found.rb json_api_kit/request/invalid.rb json_api_kit/request/parameter_name.rb
  json_api_kit/request/fieldsets.rb json_api_kit/request/fieldsets/fieldset.rb json_api_kit/anchoring.rb
  json_api_kit/linkage.rb json_api_kit/relationship_paths/step.rb json_api_kit/pagination/profile.rb
  json_api_kit/version_change/removed_filters.rb json_api_kit/version_change/removed_sorts.rb
  json_api_kit/declarations/readable.rb json_api_kit/record_url.rb json_api_kit/urls.rb
]
files = names.map do |name|
  path = File.join(upstream, name)
  raise "#{name} snapshot changed" unless Digest::SHA256.file(path).hexdigest == manifest.fetch('files').fetch(name)
  if ENV['DISCOURSE_CHECKOUT']
    actual = File.join(ENV.fetch('DISCOURSE_CHECKOUT'), 'lib', name)
    raise "upstream differs: #{name}" unless File.binread(actual) == File.binread(path)
  end
  path
end
sources = [File.join(fixtures, 'active_support_prelude.rb'), File.join(fixtures, 'json_api_kit_more_fixtures.rb'), *files]
entry = File.join(fixtures, 'json_api_kit_more_entry.rb')
groups = %w[errors request paging misc]

checks = 0
Dir.mktmpdir('mrbbc-discourse-json-api-kit-more') do |dir|
  ref = File.join(dir, 'reference.rb')
  File.write(ref, "#{sources.map { |p| "require #{p.inspect}" }.join("\n")}\n#{File.read(entry)}")
  expected = groups.map do |group|
    out, err, status = Open3.capture3({ 'LANG' => 'C.UTF-8' }, RbConfig.ruby, ref, group)
    raise "reference failed for #{group}: #{err}" unless status.success? && err.empty?
    raise "reference printed nothing for #{group}" if out.empty?

    out.b
  end

  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [*sources, entry], output: File.join(dir, "json-api-kit-more-#{value}"), value: value)
    [nil, '1'].each do |threshold|
      groups.each_with_index do |group, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, group)
        raise "json api kit more #{group} layout=#{value} GC=#{threshold.inspect}:\n#{out.b}#{err}\nwant:\n#{expected[index]}" unless
          status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
  end
end
puts "Discourse JsonApiKit errors, request pieces, anchoring and URLs: #{groups.size} groups, " \
     "#{checks} checks passed (#{names.size} whole files, 3 layouts, default/stress GC)"
