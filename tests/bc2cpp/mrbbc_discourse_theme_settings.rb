#!/usr/bin/env ruby
# Pinned Discourse lib/theme_settings_manager.rb and its bool, enum, float, integer, string, icon, list and upload subclasses
# (tests/mrbbc/discourse/upstream, checked against manifest.json), with lib/enum.rb for ThemeSetting.types, compiled whole
# and unchanged through mrbbc. What they call outside themselves (ThemeSetting rows, Theme, ThemeSettingsValidator, Upload
# and ThemeField rows, Discourse.store, Group::AUTO_GROUPS, SiteSetting's group permission flag, JSON.parse,
# String#constantize and #demodulize) comes from theme_settings_fixtures.rb, and presence from active_support_prelude.rb.
# The CRuby reference loads the same files. Each group runs in three value layouts with default and stress GC and must
# match CRuby byte for byte.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_discourse_theme_settings.rb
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
  enum.rb theme_settings_manager.rb theme_settings_manager/bool.rb theme_settings_manager/enum.rb
  theme_settings_manager/float.rb theme_settings_manager/integer.rb theme_settings_manager/string.rb
  theme_settings_manager/icon.rb theme_settings_manager/list.rb theme_settings_manager/upload.rb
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
sources = [File.join(fixtures, 'active_support_prelude.rb'), File.join(fixtures, 'theme_settings_fixtures.rb'), *files]
entry = File.join(fixtures, 'theme_settings_entry.rb')
groups = %w[create values list upload checks]

checks = 0
Dir.mktmpdir('mrbbc-discourse-theme-settings') do |dir|
  ref = File.join(dir, 'reference.rb')
  File.write(ref, "#{sources.map { |p| "require #{p.inspect}" }.join("\n")}\n#{File.read(entry)}")
  expected = groups.map do |group|
    out, err, status = Open3.capture3({ 'LANG' => 'C.UTF-8' }, RbConfig.ruby, ref, group)
    raise "reference failed for #{group}: #{err}" unless status.success? && err.empty?
    raise "reference printed nothing for #{group}" if out.empty?

    out.b
  end

  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [*sources, entry], output: File.join(dir, "theme-settings-#{value}"), value: value)
    [nil, '1'].each do |threshold|
      groups.each_with_index do |group, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, group)
        raise "theme settings #{group} layout=#{value} GC=#{threshold.inspect}:\n#{out.b}#{err}\nwant:\n#{expected[index]}" unless
          status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
  end
end
puts "Discourse ThemeSettingsManager and its types: #{groups.size} groups, " \
     "#{checks} checks passed (#{names.size} whole files, 3 layouts, default/stress GC)"
