#!/usr/bin/env ruby
# Pinned Discourse lib/json_api_kit/request/collection.rb, request/individual.rb, request/family/other.rb, the five request
# contracts and five request inputs, json_api_kit/declarations/relationship/to_one.rb, json_api_kit/default_sorts.rb,
# discourse_id.rb, discourse_lograge.rb, tag_localization_creator.rb, vendored_assets.rb, flag_query.rb,
# smtp_provider_overrides.rb, dsa/appeal_instructions.rb, markdown_endpoint/vary_middleware.rb,
# sidekiq/suppress_user_email_errors.rb, gc_stat_instrumenter.rb and request_tracker/rate_limiters/user.rb
# (tests/mrbbc/discourse/upstream, checked against manifest.json), compiled whole and unchanged through mrbbc. What they call
# outside themselves (JsonApiKit's Request, Contract and its concerns, Input, Family, Linkage, Document and DefaultSorts
# History, SiteSetting, GlobalSetting, Rails.root, Guardian, TagLocalization, RequestConstraint, Jobs, GC.stat and the rate
# limiters' Base) comes from site_more_fixtures.rb, and presence and blank? from active_support_prelude.rb. The CRuby
# reference loads the same files. Each group runs in three value layouts with default and stress GC and must match CRuby
# byte for byte.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_discourse_site_more.rb
require 'digest'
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

names = %w[
  json_api_kit/request/collection.rb json_api_kit/request/individual.rb json_api_kit/request/family/other.rb
  json_api_kit/request/contract/collection.rb json_api_kit/request/contract/individual.rb
  json_api_kit/request/contract/relationship.rb json_api_kit/request/contract/related_resource.rb
  json_api_kit/request/contract/to_one_relationship.rb json_api_kit/request/input/collection.rb
  json_api_kit/request/input/individual.rb json_api_kit/request/input/related_resource.rb
  json_api_kit/request/input/relationship.rb json_api_kit/request/input/to_one_relationship.rb
  json_api_kit/declarations/relationship/to_one.rb json_api_kit/default_sorts.rb discourse_id.rb discourse_lograge.rb
  tag_localization_creator.rb vendored_assets.rb flag_query.rb smtp_provider_overrides.rb dsa/appeal_instructions.rb
  markdown_endpoint/vary_middleware.rb sidekiq/suppress_user_email_errors.rb gc_stat_instrumenter.rb
  request_tracker/rate_limiters/user.rb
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
sources = [File.join(fixtures, 'active_support_prelude.rb'), File.join(fixtures, 'site_more_fixtures.rb'), *files]
entry = File.join(fixtures, 'site_more_entry.rb')
groups = %w[kit site rack]

checks = 0
Dir.mktmpdir('mrbbc-discourse-site-more') do |dir|
  ref = File.join(dir, 'reference.rb')
  File.write(ref, "#{sources.map { |p| "require #{p.inspect}" }.join("\n")}\n#{File.read(entry)}")
  expected = groups.map do |group|
    out, err, status = Open3.capture3({ 'LANG' => 'C.UTF-8' }, RbConfig.ruby, ref, group)
    raise "reference failed for #{group}: #{err}" unless status.success? && err.empty?
    raise "reference printed nothing for #{group}" if out.empty?

    out.b
  end

  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [*sources, entry], output: File.join(dir, "site-more-#{value}"), value: value)
    [nil, '1'].each do |threshold|
      groups.each_with_index do |group, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, group)
        raise "site more #{group} layout=#{value} GC=#{threshold.inspect}:\n#{out.b}#{err}\nwant:\n#{expected[index]}" unless
          status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
  end
end
puts "Discourse JsonApiKit request contracts and inputs, DiscourseLograge, VaryMiddleware and more: #{groups.size} groups, " \
     "#{checks} checks passed (#{names.size} whole files, 3 layouts, default/stress GC)"
