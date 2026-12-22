#!/usr/bin/env ruby
# Pinned Discourse lib/discourse_connect_base.rb, has_errors.rb, post_action_result.rb and rake_helpers.rb (tests/mrbbc/discourse/upstream, checked against manifest.json), compiled whole and
# unchanged through mrbbc: `attr_accessor(*ACCESSORS)` of a constant, `public_send` of computed names, signed payload parsing and
# building, heredoc error messages. What it calls outside itself comes from batch12_fixtures.rb. Each group runs in three value
# layouts with default and stress GC and must match CRuby byte for byte.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_discourse_batch12.rb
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

names = %w[discourse_connect_base.rb has_errors.rb post_action_result.rb rake_helpers.rb]
files = names.map do |name|
  path = File.join(upstream, name)
  raise "#{name} snapshot changed" unless Digest::SHA256.file(path).hexdigest == manifest.fetch('files').fetch(name)
  if ENV['DISCOURSE_CHECKOUT']
    actual = File.join(ENV.fetch('DISCOURSE_CHECKOUT'), 'lib', name)
    raise "upstream differs: #{name}" unless File.binread(actual) == File.binread(path)
  end
  path
end
# batch12_fixtures.rb goes first so that the Base class and the modules exist before the files reopen them.
sources = [File.join(fixtures, 'active_support_prelude.rb'), File.join(fixtures, 'batch12_fixtures.rb'), *files]
entry = File.join(fixtures, 'batch12_entry.rb')
groups = %w[parse errors payload accessors errors_module rake]

checks = 0
Dir.mktmpdir('mrbbc-discourse-batch12') do |dir|
  ref = File.join(dir, 'reference.rb')
  File.write(ref, "#{sources.map { |p| "require #{p.inspect}" }.join("\n")}\n#{File.read(entry)}")
  expected = groups.map do |group|
    out, err, status = Open3.capture3({ 'LANG' => 'C.UTF-8' }, RbConfig.ruby, "-I#{upstream}", ref, group)
    raise "reference failed for #{group}: #{err}" unless status.success? && err.empty?
    raise "reference printed nothing for #{group}" if out.empty?

    out.b
  end

  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [*sources, entry], output: File.join(dir, "batch12-#{value}"), value: value)
    [nil, '1'].each do |threshold|
      groups.each_with_index do |group, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, group)
        raise "batch12 #{group} layout=#{value} GC=#{threshold.inspect}:\n#{out.b}#{err}\nwant:\n#{expected[index]}" unless
          status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
  end
end
puts "Discourse DiscourseConnectBase, HasErrors, PostActionResult and RakeHelpers: " \
     "#{groups.size} groups, #{checks} checks passed (#{names.size} whole files, 3 layouts, default/stress GC)"
