#!/usr/bin/env ruby
# Pinned Discourse lib/mobile_detection.rb, lib/http_user_agent_encoder.rb and lib/markdown_linker.rb
# (tests/mrbbc/discourse/upstream, checked against manifest.json), compiled whole and unchanged through mrbbc.
# Each case runs in three value layouts with default and stress GC and must match CRuby byte for byte.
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

names = %w[mobile_detection.rb http_user_agent_encoder.rb markdown_linker.rb]
files = names.map do |name|
  path = File.join(upstream, name)
  raise "#{name} snapshot changed" unless Digest::SHA256.file(path).hexdigest == manifest.fetch('files').fetch(name)
  if ENV['DISCOURSE_CHECKOUT']
    actual = File.join(ENV.fetch('DISCOURSE_CHECKOUT'), 'lib', name)
    raise "upstream differs: #{name}" unless File.binread(actual) == File.binread(path)
  end
  path
end
entry = File.join(fixtures, 'more_entry.rb')

cases = [
  ['mobile', ''],
  ['mobile', 'Mozilla/5.0 (iPhone; CPU iPhone OS 17_0 like Mac OS X) Mobile/15E148'],
  ['mobile', 'Mozilla/5.0 (iPad; CPU OS 17_0 like Mac OS X) Mobile/15E148'],
  ['mobile', 'Mozilla/5.0 (Linux; Android 13) Chrome/120.0.0.0 Mobile Safari/537.36'],
  ['mobile', 'Mozilla/5.0 (X11; Linux x86_64; rv:121.0) Gecko/20100101 Firefox/121.0'],
  ['mobile', "#{'a' * 410} Chrome/120"],
  ['ua_nil'],
  ['ua_utf8', 'Mozilla/5.0 日本語'],
  ['ua_bin'],
  ['ua_ascii'],
  ['linker', 'https://meta.discourse.org', 'Home|/t/welcome/1', 'Docs|https://meta.discourse.org/docs', '__REFS__', 'About|/about', '__REFS__']
]

checks = 0
Dir.mktmpdir('mrbbc-discourse-more') do |dir|
  reference = File.join(dir, 'reference.rb')
  File.write(reference, "#{files.map { |p| "require #{p.inspect}" }.join("\n")}\n#{File.read(entry)}")
  expected = cases.map do |args|
    out, err, status = Open3.capture3({ 'LANG' => 'C.UTF-8' }, RbConfig.ruby, reference, *args)
    raise "reference failed for #{args.inspect}: #{err}" unless status.success? && err.empty?
    out.b
  end

  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [*files, entry], output: File.join(dir, "more-#{value}"), value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |args, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, *args)
        raise "more #{args.inspect} layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless
          status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
  end
end
puts "Discourse MobileDetection, HttpUserAgentEncoder and MarkdownLinker: #{cases.size} cases, #{checks} differential checks passed " \
     '(3 whole files, 3 layouts, default/stress GC)'
