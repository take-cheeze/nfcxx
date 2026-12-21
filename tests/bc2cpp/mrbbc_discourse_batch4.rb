#!/usr/bin/env ruby
# Pinned Discourse lib/xml_cleaner.rb, email/poller.rb, admin_dashboard/reports/resolved_report.rb,
# seed_data/admin_dashboard_sections.rb, json_api_kit/adapter/definition.rb and theme_store/directory_importer.rb (tests/mrbbc/discourse/upstream, checked against manifest.json), compiled whole and unchanged
# through mrbbc. What they call outside themselves (the dashboard table, the importer base, FileUtils) comes from batch4_fixtures.rb.
# The driver prepares a scratch directory for each run. Each group runs in three value layouts with default and stress GC and
# must match CRuby byte for byte.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_discourse_batch4.rb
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
  xml_cleaner.rb email/poller.rb admin_dashboard/reports/resolved_report.rb seed_data/admin_dashboard_sections.rb
  json_api_kit/adapter/definition.rb theme_store/directory_importer.rb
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
# batch4_fixtures.rb goes first so that the Base class and the modules exist before the files reopen them.
sources = [File.join(fixtures, 'active_support_prelude.rb'), File.join(fixtures, 'batch4_fixtures.rb'), *files]
entry = File.join(fixtures, 'batch4_entry.rb')
groups = %w[xml poller resolved sections definition importer]

def prepare(dir)
  FileUtils.rm_rf(dir)
  FileUtils.mkdir_p(File.join(dir, 'theme/assets'))
  FileUtils.mkdir_p(File.join(dir, 'theme/node_modules'))
  File.write(File.join(dir, 'theme/about.json'), '{"name":"t"}')
  File.write(File.join(dir, 'theme/assets/a.css'), 'a{}')
  File.write(File.join(dir, 'theme/node_modules/x.js'), 'x')
  FileUtils.mkdir_p(File.join(dir, 'temp'))
end

checks = 0
Dir.mktmpdir('mrbbc-discourse-batch4') do |dir|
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
    exe = ScriptWorldMrbbcBuild.build(sources: [*sources, entry], output: File.join(dir, "batch4-#{value}"), value: value)
    [nil, '1'].each do |threshold|
      groups.each_with_index do |group, index|
        prepare(scratch)
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, group, scratch)
        raise "batch4 #{group} layout=#{value} GC=#{threshold.inspect}:\n#{out.b}#{err}\nwant:\n#{expected[index]}" unless
          status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
  end
end
puts "Discourse XmlCleaner, Email::Poller, ResolvedReport, AdminDashboardSections, Adapter::Definition and DirectoryImporter: " \
     "#{groups.size} groups, #{checks} checks passed (#{names.size} whole files, 3 layouts, default/stress GC)"
