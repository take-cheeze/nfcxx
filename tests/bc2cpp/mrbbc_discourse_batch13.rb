#!/usr/bin/env ruby
# Pinned Discourse lib/validators/{emoji_picker_pinned_groups,integer_setting,stripped_length,censored_words}_validator.rb,
# distributed_memoizer.rb, embed_mode_handler.rb, rate_limiter/limit_exceeded.rb and request_tracker/rate_limiters/base.rb
# (tests/mrbbc/discourse/upstream, checked against manifest.json), compiled whole and unchanged through mrbbc. What they call outside
# themselves comes from batch13_fixtures.rb. Each group runs in three value layouts with default and stress GC and must match CRuby
# byte for byte.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_discourse_batch13.rb
require 'digest'
require 'fileutils'
require 'json'
require 'open3'
require 'rbconfig'
require 'set'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
fixtures = File.join(root, 'tests/mrbbc/discourse')
upstream = File.join(fixtures, 'upstream')
manifest = JSON.parse(File.read(File.join(upstream, 'manifest.json')))
raise 'Discourse fixture pin is stale' unless manifest.fetch('pin') == File.read(File.join(root, 'worlds/discourse/PIN')).strip

names = %w[
  validators/emoji_picker_pinned_groups_validator.rb validators/integer_setting_validator.rb validators/stripped_length_validator.rb
  validators/censored_words_validator.rb distributed_memoizer.rb embed_mode_handler.rb rate_limiter/limit_exceeded.rb
  request_tracker/rate_limiters/base.rb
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
# batch13_fixtures.rb goes first so that the Base class and the modules exist before the files reopen them.
sources = [File.join(fixtures, 'active_support_prelude.rb'), File.join(fixtures, 'batch13_fixtures.rb'), *files]
entry = File.join(fixtures, 'batch13_entry.rb')
groups = %w[emoji integer stripped censored memoize embed limit base]

checks = 0
Dir.mktmpdir('mrbbc-discourse-batch13') do |dir|
  ref = File.join(dir, 'reference.rb')
  File.write(ref, "#{sources.map { |p| "require #{p.inspect}" }.join("\n")}\n#{File.read(entry)}")
  expected = groups.map do |group|
    out, err, status = Open3.capture3({ 'LANG' => 'C.UTF-8' }, RbConfig.ruby, ref, group)
    raise "reference failed for #{group}: #{err}" unless status.success? && err.empty?
    raise "reference printed nothing for #{group}" if out.empty?

    out.b
  end

  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [*sources, entry], output: File.join(dir, "batch13-#{value}"), value: value)
    [nil, '1'].each do |threshold|
      groups.each_with_index do |group, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, group)
        raise "batch13 #{group} layout=#{value} GC=#{threshold.inspect}:\n#{out.b}#{err}\nwant:\n#{expected[index]}" unless
          status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
  end
end
puts "Discourse validators, DistributedMemoizer, EmbedModeHandler, LimitExceeded and RateLimiters::Base: " \
     "#{groups.size} groups, #{checks} checks passed (#{names.size} whole files, 3 layouts, default/stress GC)"
