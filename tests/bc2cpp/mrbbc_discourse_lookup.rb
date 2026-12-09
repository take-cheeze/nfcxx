#!/usr/bin/env ruby
# Pinned Discourse lib/version.rb, lib/timeline_lookup.rb, lib/plugin/filter.rb, lib/plugin/filter_manager.rb,
# lib/second_factor/auth_manager_result.rb and lib/onebox/file_type_finder.rb (tests/mrbbc/discourse/upstream, checked
# against manifest.json), compiled whole and unchanged through mrbbc. lookup_prelude.rb only declares the SecondFactor
# namespace. Each case runs in three value layouts with default and stress GC and must match CRuby byte for byte.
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

names = %w[version.rb timeline_lookup.rb plugin/filter_manager.rb plugin/filter.rb second_factor/auth_manager_result.rb
           onebox/file_type_finder.rb]
files = names.map do |name|
  path = File.join(upstream, name)
  raise "#{name} snapshot changed" unless Digest::SHA256.file(path).hexdigest == manifest.fetch('files').fetch(name)
  if ENV['DISCOURSE_CHECKOUT']
    actual = File.join(ENV.fetch('DISCOURSE_CHECKOUT'), 'lib', name)
    raise "upstream differs: #{name}" unless File.binread(actual) == File.binread(path)
  end
  path
end
prelude = File.join(fixtures, 'lookup_prelude.rb')
entry = File.join(fixtures, 'lookup_entry.rb')

cases = [
  ['version'],
  ['timeline', '-'],
  ['timeline', '-', '1:5'],
  ['timeline', '-', '1:5', '2:5', '3:4', '4:4', '5:0'],
  ['timeline', '2', '1:9', '2:8', '3:7', '4:6', '5:5', '6:4', '7:3'],
  ['timeline', '3', '1:9', '2:9', '3:9', '4:9', '5:9', '6:9', '7:2'],
  ['timeline', '1', '1:3', '2:2', '3:1'],
  ['timeline', '10', '1:3', 'x', '3:1'],
  ['timeline', '10', 'x'],
  ['timeline_n', '1000', '7', '300'],
  ['timeline_n', '1000', '1', '300'],
  ['timeline_n', '301', '1', '300'],
  ['timeline_n', '300', '3', '300'],
  ['timeline_n', '50', '1', '7'],
  ['filter'],
  ['second_factor'],
  ['file_type', 'Gemfile', 'GEMFILE', 'cheffile.lock', 'Boxfile', 'CMake.in', 'x.html.hbs', 'a.HTML.Handlebars',
   'thesis.bib', 'config.ru', '.simplecov', 'style.sty', 'doc.latex', 'main.rb', 'archive.tar.gz', 'Makefile',
   'trailing.', '.bashrc', '', 'no_ext', 'a.b.c.PY']
]

checks = 0
Dir.mktmpdir('mrbbc-discourse-lookup') do |dir|
  reference = File.join(dir, 'reference.rb')
  File.write(reference, "#{[prelude, *files].map { |p| "require #{p.inspect}" }.join("\n")}\n#{File.read(entry)}")
  expected = cases.map do |args|
    out, err, status = Open3.capture3({ 'LANG' => 'C.UTF-8' }, RbConfig.ruby, reference, *args)
    raise "reference failed for #{args.inspect}: #{err}" unless status.success? && err.empty?
    out.b
  end

  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [prelude, *files, entry], output: File.join(dir, "lookup-#{value}"), value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |args, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, *args)
        raise "lookup #{args.inspect} layout=#{value} GC=#{threshold.inspect}:\n#{out}#{err}\nwant:\n#{expected[index]}" unless
          status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
  end
end
puts "Discourse Version, TimelineLookup, Plugin::Filter, SecondFactor::AuthManagerResult and Onebox::FileTypeFinder: " \
     "#{cases.size} cases, #{checks} differential checks passed (6 whole files, 3 layouts, default/stress GC)"
