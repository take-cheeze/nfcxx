#!/usr/bin/env ruby
# Pinned Discourse lib/i18n/backend/fallback_locale_list.rb, middleware/enforce_hostname.rb,
# middleware/track_view_session_id_injector.rb, compression/pipeline.rb, site_settings/hidden_provider.rb,
# discourse_mcp/output_schema.rb, onebox/mixins/github_body.rb, group_lookup.rb, nested_replies/ancestor_walker.rb,
# disk_space.rb, guardian/ensure_magic.rb and pbkdf2.rb (tests/mrbbc/discourse/upstream, checked against manifest.json),
# compiled whole and unchanged through mrbbc. What they call outside themselves (LocaleSiteSetting, Rack's header names,
# RailsMultisite, Discourse's store, utils and hostname, SecureRandom, FileUtils, compression strategies, UpcomingChanges,
# DiscoursePluginRegistry, Onebox::Engine, Group, DB, Upload, OptimizedImage, Rails.root and OpenSSL::KDF) comes from
# app_more_fixtures.rb, and presence from active_support_prelude.rb. The CRuby reference loads the same files. Each group
# runs in three value layouts with default and stress GC and must match CRuby byte for byte.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_discourse_app_more.rb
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
  i18n/backend/fallback_locale_list.rb middleware/enforce_hostname.rb middleware/track_view_session_id_injector.rb
  compression/pipeline.rb site_settings/hidden_provider.rb discourse_mcp/output_schema.rb
  onebox/mixins/github_body.rb group_lookup.rb nested_replies/ancestor_walker.rb disk_space.rb
  guardian/ensure_magic.rb pbkdf2.rb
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
sources = [File.join(fixtures, 'active_support_prelude.rb'), File.join(fixtures, 'app_more_fixtures.rb'), *files]
entry = File.join(fixtures, 'app_more_entry.rb')
groups = %w[web settings data guard]

checks = 0
Dir.mktmpdir('mrbbc-discourse-app-more') do |dir|
  ref = File.join(dir, 'reference.rb')
  File.write(ref, "#{sources.map { |p| "require #{p.inspect}" }.join("\n")}\n#{File.read(entry)}")
  expected = groups.map do |group|
    out, err, status = Open3.capture3({ 'LANG' => 'C.UTF-8' }, RbConfig.ruby, ref, group)
    raise "reference failed for #{group}: #{err}" unless status.success? && err.empty?
    raise "reference printed nothing for #{group}" if out.empty?

    out.b
  end

  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [*sources, entry], output: File.join(dir, "app-more-#{value}"), value: value)
    [nil, '1'].each do |threshold|
      groups.each_with_index do |group, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, group)
        raise "app more #{group} layout=#{value} GC=#{threshold.inspect}:\n#{out.b}#{err}\nwant:\n#{expected[index]}" unless
          status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
  end
end
puts "Discourse FallbackLocaleList, two middlewares, DiskSpace and eight more: #{groups.size} groups, " \
     "#{checks} checks passed (#{names.size} whole files, 3 layouts, default/stress GC)"
