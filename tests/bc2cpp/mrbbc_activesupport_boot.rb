#!/usr/bin/env ruby
# frozen_string_literal: true

# ActiveSupport booted as a closed program (docs/notes/discourse-closed-world-audit.md, "ActiveSupport as a closed program:
# where the boot stands"): `require 'active_support'` and `active_support/core_ext/object/blank`, every file compiled in.
#
#   ACTIVESUPPORT_GEMS=DIR bundle exec ruby tests/bc2cpp/mrbbc_activesupport_boot.rb
#
# DIR is the directory of `gem install --install-dir DIR activesupport` (8.1: its gems/ and specifications/). Without it, or
# when it has no activesupport, the test SKIPs (exit 0, a "SKIP" line), as the census does without a Discourse checkout; CI
# sets none. With it:
#   1. a boot program (the two requires, then a method that prints blank?, present? and ActiveSupport::VERSION::STRING) runs
#      under CRuby with GEM_HOME and GEM_PATH set to DIR: the reference output;
#   2. scripts/mrbbc-gem-sources.rb lists the files that run loaded, with the closed world prelude first;
#   3. scripts/mrbbc-eval-units.rb discover --interp finds the strings the boot gives class_eval / module_eval (MRBBC_LOWER_LENIENT=1:
#      a refusal of code the boot does not run does not stop it), iterating to a fixed point in nfcast-rb;
#   4. the program is built (the units, then the list) and its output must equal the reference.
# The boot completes: the native program prints what CRuby does.
require 'fileutils'
require 'json'
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
# Active Support defines core methods again (Time#+, among others), which the closed world otherwise refuses: every lowering
# of this test (the boot's discovery and the build) takes --allow-core-redef
ENV['BC2CPP_MRBBC_ALLOW_CORE_REDEF'] = '1'
gems = ENV.fetch('ACTIVESUPPORT_GEMS', '')
if gems.empty?
  puts 'SKIP ACTIVESUPPORT_GEMS is not set (the directory of `gem install --install-dir DIR activesupport`)'
  exit 0
end
gems = File.expand_path(gems)
unless Dir.glob(File.join(gems, 'gems', 'activesupport-*')).any?
  puts "SKIP ACTIVESUPPORT_GEMS=#{gems} has no gems/activesupport-*"
  exit 0
end

ruby = RbConfig.ruby
clean_env = { 'GEM_HOME' => gems, 'GEM_PATH' => gems }
# a child that runs CRuby with the gem directory (the reference run, the source list) must not load this test's bundle: with
# GEM_HOME replaced it would not find the bundle's gems
host = lambda do |*cmd|
  if defined?(Bundler)
    Bundler.with_unbundled_env { Open3.capture3(clean_env, *cmd) }
  else
    Open3.capture3(clean_env, *cmd)
  end
end
checks = 0
Dir.mktmpdir('mrbbc-activesupport-boot') do |dir|
  entry = File.join(dir, 'boot.rb')
  File.write(entry, <<~RUBY)
    require 'active_support'
    require 'active_support/core_ext/object/blank'
    def run
      puts [nil.blank?, 'x'.present?, ActiveSupport::VERSION::STRING].inspect
    end
    run
  RUBY

  expected, err, st = host.call(ruby, entry)
  raise "the reference run under CRuby failed:\n#{err}" unless st.success?
  checks += 1

  sources = File.join(dir, 'sources.txt')
  _, err, st = host.call(ruby, File.join(root, 'scripts/mrbbc-gem-sources.rb'), entry, '--gem-home', gems, '-o', sources)
  raise "mrbbc-gem-sources.rb failed:\n#{err}" unless st.success?
  list = File.readlines(sources, chomp: true)
  raise 'the closed world prelude is not first' unless list.first == File.join(root, 'tests/mrbbc/runtime/closed_world_prelude.rb')
  checks += 1

  units = File.join(dir, 'units.json')
  _, err, st = Open3.capture3({ 'MRBBC_LOWER_LENIENT' => '1' }, ruby, File.join(root, 'scripts/mrbbc-eval-units.rb'), 'discover',
                              '--interp', sources, '-o', units)
  raise "discover --interp failed (the boot does not complete yet):\n#{err.lines.last(12).join}" unless st.success?
  unit_rb = File.join(dir, 'units.rb')
  _, err, st = Open3.capture3(ruby, File.join(root, 'scripts/mrbbc-eval-units.rb'), 'generate', units, '-o', unit_rb)
  raise "generate failed:\n#{err}" unless st.success?
  checks += 1

  exe = ScriptWorldMrbbcBuild.build(sources: [unit_rb, *list], output: File.join(dir, 'boot'))
  out, err, st = Open3.capture3(exe)
  raise "the built boot failed:\n#{err}" unless st.success?
  raise "the built boot printed #{out.inspect}, CRuby #{expected.inspect}" unless out == expected
  checks += 1
  puts "ActiveSupport boot: #{JSON.parse(File.read(units)).size} eval units; output #{out.strip}"
end
puts "mrbbc-activesupport-boot: #{checks} checks passed"
