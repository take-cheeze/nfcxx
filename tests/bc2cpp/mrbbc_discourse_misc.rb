#!/usr/bin/env ruby
# Pinned Discourse lib/json_api_kit/page/limits.rb, json_api_kit/bad_parameter.rb, validators/objects_setting_validator.rb,
# second_factor/actions/confirm_email.rb, middleware/missing_avatars.rb and disk_cache_eviction.rb (tests/mrbbc/discourse/upstream,
# checked against manifest.json), compiled whole and unchanged through mrbbc. What they call outside themselves (Discourse,
# I18n, the schema validator, the second-factor Base, Rails.root, FileUtils) comes from misc_fixtures.rb. The driver prepares a
# scratch directory (an avatar-less public/, a cache/ of files with fixed mtimes) for each run. Each group runs in three value
# layouts with default and stress GC and must match CRuby byte for byte.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_discourse_misc.rb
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

names = %w[
  json_api_kit/error.rb json_api_kit/bad_request.rb json_api_kit/page/limits.rb json_api_kit/bad_parameter.rb
  validators/objects_setting_validator.rb second_factor/actions/confirm_email.rb middleware/missing_avatars.rb
  disk_cache_eviction.rb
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
# misc_fixtures.rb goes first so that the Base class and the modules exist before the files reopen them.
sources = [File.join(fixtures, 'active_support_prelude.rb'), *files.first(2), File.join(fixtures, 'misc_fixtures.rb'), *files.drop(2)]
entry = File.join(fixtures, 'misc_entry.rb')
groups = %w[limits bad objects confirm avatars evict]

def prepare(dir)
  FileUtils.rm_rf(dir)
  FileUtils.mkdir_p(File.join(dir, 'public/uploads/default/avatars'))
  FileUtils.mkdir_p(File.join(dir, 'public/images'))
  File.write(File.join(dir, 'public/images/d-logo-sketch-small.png'), "PNG placeholder")
  FileUtils.mkdir_p(File.join(dir, 'cache'))
  %w[e d a c b].each_with_index do |name, index|
    path = File.join(dir, 'cache', name)
    File.write(path, name)
    File.utime(Time.at(1_700_000_000 + (index + 1) * 100), Time.at(1_700_000_000 + (index + 1) * 100), path)
  end
end

checks = 0
Dir.mktmpdir('mrbbc-discourse-misc') do |dir|
  scratch = File.join(dir, 'scratch')
  ref = File.join(dir, 'reference.rb')
  File.write(ref, "#{sources.map { |p| "require #{p.inspect}" }.join("\n")}\n#{File.read(entry)}")
  expected = groups.map do |group|
    prepare(scratch)
    out, err, status = Open3.capture3({ 'LANG' => 'C.UTF-8' }, RbConfig.ruby, ref, group, scratch)
    raise "reference failed for #{group}: #{err}" unless status.success? && err.empty?
    raise "reference printed nothing for #{group}" if out.empty?

    out.b
  end

  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [*sources, entry], output: File.join(dir, "misc-#{value}"), value: value)
    [nil, '1'].each do |threshold|
      groups.each_with_index do |group, index|
        prepare(scratch)
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, group, scratch)
        raise "misc #{group} layout=#{value} GC=#{threshold.inspect}:\n#{out.b}#{err}\nwant:\n#{expected[index]}" unless
          status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
  end
end
puts "Discourse Page::Limits, BadParameter, ObjectsSettingValidator, ConfirmEmail, MissingAvatars and DiskCacheEviction: " \
     "#{groups.size} groups, #{checks} checks passed (#{names.size} whole files, 3 layouts, default/stress GC)"
