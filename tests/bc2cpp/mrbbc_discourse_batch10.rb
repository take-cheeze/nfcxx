#!/usr/bin/env ruby
# Pinned Discourse lib/final_destination/connector.rb, topic_retriever.rb, json_api_kit/version_change/declarations.rb and
# json_api_kit/resource.rb (tests/mrbbc/discourse/upstream, checked against manifest.json), compiled whole and unchanged through
# mrbbc. What they call outside themselves (Socket and Addrinfo, redis and the embedding lookups, the declaration classes, the
# Resource's modules) comes from batch10_fixtures.rb. Each group runs in three value layouts with default and stress GC and must
# match CRuby byte for byte.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_discourse_batch10.rb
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

names = %w[final_destination/connector.rb topic_retriever.rb json_api_kit/version_change/declarations.rb json_api_kit/resource.rb]
files = names.map do |name|
  path = File.join(upstream, name)
  raise "#{name} snapshot changed" unless Digest::SHA256.file(path).hexdigest == manifest.fetch('files').fetch(name)
  if ENV['DISCOURSE_CHECKOUT']
    actual = File.join(ENV.fetch('DISCOURSE_CHECKOUT'), 'lib', name)
    raise "upstream differs: #{name}" unless File.binread(actual) == File.binread(path)
  end
  path
end
# batch10_fixtures.rb goes first so that the Base class and the modules exist before the files reopen them.
sources = [File.join(fixtures, 'active_support_prelude.rb'), File.join(fixtures, 'batch10_fixtures.rb'), *files]
entry = File.join(fixtures, 'batch10_entry.rb')
groups = %w[connector retriever declarations resource]

checks = 0
Dir.mktmpdir('mrbbc-discourse-batch10') do |dir|
  ref = File.join(dir, 'reference.rb')
  File.write(ref, "#{sources.map { |p| "require #{p.inspect}" }.join("\n")}\n#{File.read(entry)}")
  expected = groups.map do |group|
    out, err, status = Open3.capture3({ 'LANG' => 'C.UTF-8' }, RbConfig.ruby, ref, group)
    raise "reference failed for #{group}: #{err}" unless status.success? && err.empty?
    raise "reference printed nothing for #{group}" if out.empty?

    out.b
  end

  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [*sources, entry], output: File.join(dir, "batch10-#{value}"), value: value)
    [nil, '1'].each do |threshold|
      groups.each_with_index do |group, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, group)
        raise "batch10 #{group} layout=#{value} GC=#{threshold.inspect}:\n#{out.b}#{err}\nwant:\n#{expected[index]}" unless
          status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
  end
end
puts "Discourse FinalDestination::Connector, TopicRetriever, VersionChange::Declarations and JsonApiKit::Resource: " \
     "#{groups.size} groups, #{checks} checks passed (#{names.size} whole files, 3 layouts, default/stress GC)"
