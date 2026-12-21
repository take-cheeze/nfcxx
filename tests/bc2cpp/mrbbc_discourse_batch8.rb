#!/usr/bin/env ruby
# Pinned Discourse lib/migration/base_dropper.rb, column_dropper.rb, table_dropper.rb, badge_posts_view_manager.rb,
# admin_dashboard/reports/layout_updater.rb, stylesheet/manager/scss_checker.rb and
# validators/pop3_polling_enabled_setting_validator.rb (tests/mrbbc/discourse/upstream, checked against manifest.json), compiled
# whole and unchanged through mrbbc. What they call outside themselves (a recording DB, the report table and registry, Theme's
# query chain, SiteSetting, I18n and the e-mail settings validator) comes from batch8_fixtures.rb. Each group runs in three value
# layouts with default and stress GC and must match CRuby byte for byte.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_discourse_batch8.rb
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
  migration/base_dropper.rb migration/column_dropper.rb migration/table_dropper.rb badge_posts_view_manager.rb
  admin_dashboard/reports/layout_updater.rb stylesheet/manager/scss_checker.rb validators/pop3_polling_enabled_setting_validator.rb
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
# batch8_fixtures.rb goes first so that the Base class and the modules exist before the files reopen them.
sources = [File.join(fixtures, 'active_support_prelude.rb'), File.join(fixtures, 'batch8_fixtures.rb'), *files]
entry = File.join(fixtures, 'batch8_entry.rb')
groups = %w[names droppers view layout scss pop3]

checks = 0
Dir.mktmpdir('mrbbc-discourse-batch8') do |dir|
  ref = File.join(dir, 'reference.rb')
  File.write(ref, "#{sources.map { |p| "require #{p.inspect}" }.join("\n")}\n#{File.read(entry)}")
  expected = groups.map do |group|
    out, err, status = Open3.capture3({ 'LANG' => 'C.UTF-8' }, RbConfig.ruby, "-I#{upstream}", "-I#{File.join(fixtures, 'ref_lib')}", ref, group)
    raise "reference failed for #{group}: #{err}" unless status.success? && err.empty?
    raise "reference printed nothing for #{group}" if out.empty?

    out.b
  end

  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [*sources, entry], output: File.join(dir, "batch8-#{value}"), value: value)
    [nil, '1'].each do |threshold|
      groups.each_with_index do |group, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, group)
        raise "batch8 #{group} layout=#{value} GC=#{threshold.inspect}:\n#{out.b}#{err}\nwant:\n#{expected[index]}" unless
          status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
  end
end
puts "Discourse Migration droppers, BadgePostsViewManager, LayoutUpdater, ScssChecker and POP3 validator: " \
     "#{groups.size} groups, #{checks} checks passed (#{names.size} whole files, 3 layouts, default/stress GC)"
