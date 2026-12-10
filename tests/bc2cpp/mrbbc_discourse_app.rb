#!/usr/bin/env ruby
# Pinned Discourse lib/wizard/field.rb, navigation_destination.rb, discourse_event.rb, configurable_urls.rb, onebox/movie.rb,
# email_backup_token.rb, i18n/i18n_interpolation_keys_finder.rb, route_format.rb, second_factor/bad_challenge.rb and
# acl/mixed_target_error.rb (tests/mrbbc/discourse/upstream, checked against manifest.json), compiled whole and unchanged
# through mrbbc. What they call outside themselves (I18n, SiteSetting.faq_url, Discourse's URLs, Redis, warnings and
# deprecations, SecureRandom.hex, Integer#day, the SecondFactor namespace) comes from app_fixtures.rb, and presence from
# active_support_prelude.rb. The CRuby reference loads the same files. Each group runs in three value layouts with default
# and stress GC and must match CRuby byte for byte.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_discourse_app.rb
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
  wizard/field.rb navigation_destination.rb discourse_event.rb configurable_urls.rb
  onebox/movie.rb email_backup_token.rb i18n/i18n_interpolation_keys_finder.rb route_format.rb
  second_factor/bad_challenge.rb acl/mixed_target_error.rb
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
sources = [File.join(fixtures, 'active_support_prelude.rb'), File.join(fixtures, 'app_fixtures.rb'), *files]
entry = File.join(fixtures, 'app_entry.rb')
groups = %w[wizard nav events misc]

checks = 0
Dir.mktmpdir('mrbbc-discourse-app') do |dir|
  ref = File.join(dir, 'reference.rb')
  File.write(ref, "#{sources.map { |p| "require #{p.inspect}" }.join("\n")}\n#{File.read(entry)}")
  expected = groups.map do |group|
    out, err, status = Open3.capture3({ 'LANG' => 'C.UTF-8' }, RbConfig.ruby, ref, group)
    raise "reference failed for #{group}: #{err}" unless status.success? && err.empty?
    raise "reference printed nothing for #{group}" if out.empty?

    out.b
  end

  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [*sources, entry], output: File.join(dir, "app-#{value}"), value: value)
    [nil, '1'].each do |threshold|
      groups.each_with_index do |group, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, group)
        raise "app #{group} layout=#{value} GC=#{threshold.inspect}:\n#{out.b}#{err}\nwant:\n#{expected[index]}" unless
          status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
  end
end
puts "Discourse Wizard::Field, NavigationDestination, DiscourseEvent and seven more: #{groups.size} groups, " \
     "#{checks} checks passed (#{names.size} whole files, 3 layouts, default/stress GC)"
