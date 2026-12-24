#!/usr/bin/env ruby
# frozen_string_literal: true

# The files that wait for the first use of their constant (Module#autoload, as Zeitwerk sets a Rails application up), for a require
# below the load path or for a load: scripts/discourse-world-sources.rb --waiting writes them as FILE#D with a source of their names,
# and tests/mrbbc/autoload, built from them, prints what CRuby prints: the same files run at the same places.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_autoload.rb
require 'json'
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'
require_relative '../../scripts/discourse-world-sources'

dir = File.expand_path('../mrbbc/autoload', __dir__)
expected, err, st = Open3.capture3(RbConfig.ruby, File.join(dir, 'main.rb'))
raise "reference: #{err}" unless st.success?

checks = 0
Dir.mktmpdir('mrbbc-autoload') do |tmp|
  libs = Dir.glob('lib/**/*.rb', base: dir).sort
  unloaded = ['lib/plain.rb'] # a file that the recorded boot did not load: it is found below the load path (later_paths)
  # what scripts/world-discover.rb records of a run (init/setup.rb is `load`ed: a script, and no feature)
  manifest = {
    'ruby' => { 'version' => RUBY_VERSION }, 'root' => dir, 'entry' => '$WORLD/main.rb', 'recorder_compilations' => [],
    'compilations' => [{ 'kind' => 'file', 'path' => '$WORLD/boot.rb', 'caller' => '$WORLD/main.rb', 'line' => 5,
                         'within' => { 'path' => '$WORLD/main.rb', 'lines' => [5] } }],
    'owner_ancestors' => [], 'final_load_path' => ['$WORLD/lib'],
    'scripts' => ['main.rb', 'boot.rb', *(libs - unloaded), 'init/setup.rb'].map { |f| { 'path' => "$WORLD/#{f}" } },
    'loaded_features' => ['boot.rb', *(libs - unloaded)].map { |f| { 'path' => "$WORLD/#{f}", 'kind' => 'ruby' } }
  }
  path = File.join(tmp, 'manifest.json')
  File.write(path, JSON.generate(manifest))
  waiting = File.join(tmp, 'waiting.rb')
  files, = DiscourseWorldSources.list(path, split: true, defer: true, waiting: waiting)
  names = files.map { |f| f.delete_prefix("#{dir}/") }
  waits = names.select { |f| f.end_with?('#D') }.map { |f| f.delete_suffix('#D') }.sort
  raise "waiting: #{waits}" unless waits == [*libs, 'init/setup.rb'].sort
  raise "files: #{names}" unless names[1] == waiting && names.last(2) == %w[boot.rb main.rb]
  raise File.read(waiting) unless File.read(waiting).include?(%(MRBBC_DEFERRED_FEATURES["named/part"] = "#{dir}/lib/named/part.rb"))

  %w[8 4].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: files, output: File.join(tmp, "autoload-#{value}"), value: value)
    [nil, '1'].each do |threshold|
      out, err, st = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
      raise "layout=#{value} GC=#{threshold.inspect}:\n#{out}#{err}\nwant:\n#{expected}" unless st.success? && err.empty? && out == expected

      checks += 1
    end
  end
end
puts "autoload: #{checks} checks passed"
