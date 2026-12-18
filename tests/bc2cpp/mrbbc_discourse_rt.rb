#!/usr/bin/env ruby
# Pinned Discourse lib/request_tracker/rate_limiters/stack.rb, plaintext_mentions.rb,
# validators/email_address_validator.rb,
# site_settings/dependency_graph.rb and json_api_kit/api_version.rb (tests/mrbbc/discourse/upstream, checked against
# manifest.json), compiled whole and unchanged through mrbbc. What they call outside themselves (TSort, Date, Mail::Address,
# JsonApiKit::BadRequest, User, SiteSetting, ERB::Util, UrlHelper, PrettyText::Helpers and Discourse.base_path) comes from
# rt_fixtures.rb; the CRuby reference loads the real tsort and date instead of the stand-ins. Each group runs in three value
# layouts with default and stress GC and must match CRuby byte for byte.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_discourse_rt.rb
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
  request_tracker/rate_limiters/stack.rb plaintext_mentions.rb validators/email_address_validator.rb
  site_settings/dependency_graph.rb json_api_kit/api_version.rb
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
sources = [File.join(fixtures, 'active_support_prelude.rb'), File.join(fixtures, 'rt_fixtures.rb'), *files]
entry = File.join(fixtures, 'rt_entry.rb')
groups = %w[stack mentions email settings]

checks = 0
Dir.mktmpdir('mrbbc-discourse-rt') do |dir|
  ref = File.join(dir, 'reference.rb')
  File.write(ref, "require 'tsort'\nrequire 'date'\n#{sources.map { |p| "require #{p.inspect}" }.join("\n")}\n#{File.read(entry)}")
  expected = groups.map do |group|
    out, err, status = Open3.capture3({ 'LANG' => 'C.UTF-8' }, RbConfig.ruby, ref, group)
    raise "reference failed for #{group}: #{err}" unless status.success? && err.empty?
    raise "reference printed nothing for #{group}" if out.empty?

    out.b
  end

  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [*sources, entry], output: File.join(dir, "rt-#{value}"), value: value)
    [nil, '1'].each do |threshold|
      groups.each_with_index do |group, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, group)
        raise "rt #{group} layout=#{value} GC=#{threshold.inspect}:\n#{out.b}#{err}\nwant:\n#{expected[index]}" unless
          status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
  end
end
puts "Discourse rate-limiter Stack, PlaintextMentions, EmailAddressValidator, DependencyGraph and ApiVersion: " \
     "#{groups.size} groups, #{checks} checks passed (#{names.size} whole files, 3 layouts, default/stress GC)"
