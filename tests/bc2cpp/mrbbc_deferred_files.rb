#!/usr/bin/env ruby
# frozen_string_literal: true

# A file that an evaluated string loads in its middle runs when the string requires it, not at its place in the source list: a
# Discourse plugin.rb (Plugin::Instance#activate! gives it to instance_eval) defines PLUGIN_NAME and then requires the engine that reads
# it. scripts/discourse-world-sources.rb --defer-evaluated writes such a file as FILE#D, scripts/mrbbc-eval-units.rb makes the unit
# of the string, and tests/mrbbc/deferred_files, built from both, prints what CRuby prints.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_deferred_files.rb
require 'digest'
require 'json'
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'
require_relative '../../scripts/discourse-world-sources'

root = File.expand_path('../..', __dir__)
dir = File.join(root, 'tests/mrbbc/deferred_files')
main = File.join(dir, 'main.rb')
expected, err, st = Open3.capture3(RbConfig.ruby, main)
raise "reference: #{err}" unless st.success?

line = ->(file, text) { File.readlines(File.join(dir, file)).index { |l| l.include?(text) } + 1 }
load = ->(file, by, text) { { 'kind' => 'file', 'path' => "$WORLD/#{file}", 'caller' => "$WORLD/#{by}", 'line' => line.(by, text), 'within' => { 'path' => '$WORLD/main.rb', 'lines' => [line.('main.rb', 'activate!')] } } }

checks = 0
Dir.mktmpdir('mrbbc-deferred') do |tmp|
  source = File.join(dir, 'plugin.rb')
  File.write(File.join(tmp, 'plugin-source.rb'), File.read(source))
  # what scripts/world-discover.rb records of the run
  manifest = {
    'ruby' => { 'version' => RUBY_VERSION }, 'root' => dir, 'recorder_compilations' => [], 'scripts' => [], 'owner_ancestors' => [],
    'loaded_features' => %w[lib/helper.rb lib/engine.rb main.rb].map { |f| { 'path' => "$WORLD/#{f}", 'kind' => 'ruby' } },
    'compilations' => [
      { 'kind' => 'eval', 'path' => '$WORLD/plugin.rb', 'caller' => '$WORLD/main.rb', 'line' => line.('main.rb', 'instance_eval File'),
        'receiver' => 'Plugin::Instance', 'receiver_kind' => 'instance', 'source' => 'plugin-source.rb' },
      load.('lib/engine.rb', 'plugin.rb', 'require_relative("lib/engine")'), load.('lib/helper.rb', 'lib/engine.rb', 'require_relative')
    ]
  }
  path = File.join(tmp, 'manifest.json')
  File.write(path, JSON.generate(manifest))
  files, = DiscourseWorldSources.list(path, split: true, defer: true)
  names = files.last(3).map { |f| f.delete_prefix("#{dir}/") }
  raise "files: #{names}" unless names == %w[lib/helper.rb#D lib/engine.rb#D main.rb]

  units = File.join(tmp, 'units.json')
  unit_rb = File.join(tmp, 'units.rb')
  tool = File.join(root, 'scripts/mrbbc-eval-units.rb')
  [['manifest', path, '-o', units], ['generate', units, '-o', unit_rb]].each do |args|
    out, st = Open3.capture2e(RbConfig.ruby, tool, *args)
    raise "#{args.first}: #{out}" unless st.success? && !out.include?('left out')
  end
  %w[8 4].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [files.first, unit_rb, *files.last(3)], output: File.join(tmp, "deferred-#{value}"), value: value)
    [nil, '1'].each do |threshold|
      out, err, st = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
      raise "layout=#{value} GC=#{threshold.inspect}:\n#{out}#{err}\nwant:\n#{expected}" unless st.success? && err.empty? && out == expected

      checks += 1
    end
  end
end
puts "deferred files: #{checks} checks passed"
