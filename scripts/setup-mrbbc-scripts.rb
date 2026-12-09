#!/usr/bin/env ruby
# Build the driver's compiled helpers (scripts/nfcxx-mrbbc.rb, HELPER_LIST) as standalone executables through
# mrbbc -> Path B -> QBE, into build/mrbbc-scripts, each with its stamp (NAME.stamp: the build's inputs and their digest, which
# the driver's freshness check reads). Runs under bundle exec (bc2cpp needs the Gemfile's prism); scripts/setup-mrbbc-scripts.sh
# checks the prerequisites first and is the usual way in.
#
# Usage: ruby scripts/setup-mrbbc-scripts.rb [--script=NAME... | --all | --mrb-scripts] [--check | --force] [OUTPUT_DIR]
#   (default: --script=nfcxx-state-records; --script repeats; --mrb-scripts builds scripts/mrb.rb's MRB_SCRIPT_LIST). A helper whose stamp's digest matches the current inputs and settings is not
#   rebuilt: its time is refreshed. --check builds nothing and fails when a helper would be built (no bundler needed).
#   --force rebuilds regardless. --cache-key prints a digest of every file the helpers can be built from (CI cache keys).
require 'optparse'
require 'open3'
require_relative '../bc2cpp/tools/script_world/mrbbc_build'
require_relative 'nfcxx-mrbbc'

# a superset of what any helper's build reads (the stamp has the exact list): the cache key of build/mrbbc-scripts in CI
CACHE_KEY_FILES = %w[bc2cpp/tools/bc2cpp/**/*.rb bc2cpp/tools/mrbc_rb/**/*.rb bc2cpp/tools/script_world/*.rb tools/mrbbc/*
                     tests/mrbbc/runtime/*.{c,h,inc} tests/mrbbc/runtime/onigmo.sh scripts/nfcxx-mrbbc.rb
                     scripts/setup-mrbbc-scripts.rb scripts/setup-mrbbc-scripts.sh scripts/setup-mrbbc.sh scripts/pathb-qbe-emit.rb
                     Gemfile.lock].freeze

targets = ['nfcxx-state-records']
explicit = nil
mode = :build
parser = OptionParser.new do |opts|
  opts.banner = 'usage: setup-mrbbc-scripts.rb [--script=NAME... | --all | --mrb-scripts] [--check | --force | --cache-key] [OUTPUT_DIR]'
  opts.on('--script=NAME', NfcxxMrbbc::BUILDS.keys) { |name| (explicit ||= []) << name; targets = explicit }
  opts.on('--all', 'every helper') { targets = NfcxxMrbbc::HELPERS.keys }
  opts.on('--mrb-scripts', 'every script of scripts/mrb.rb') { targets = NfcxxMrbbc::MRB_SCRIPT_LIST.map(&:name) }
  opts.on('--check', 'build nothing; fail when a helper is missing or stale') { mode = :check }
  opts.on('--force', 'rebuild even when the stamp says the inputs are unchanged') { mode = :force }
  opts.on('--cache-key', 'print a digest of every file the helpers are built from') { mode = :cache_key }
end
begin
  parser.parse!
rescue OptionParser::ParseError => e
  abort e.message
end
abort parser.to_s if ARGV.size > 1
root = NfcxxMrbbc::ROOT
output = File.expand_path(ARGV.fetch(0, File.join(root, 'build/mrbbc-scripts')))

if mode == :cache_key
  files = NfcxxMrbbc::BUILDS.values.flat_map { |h| h.build + h.stale } +
          CACHE_KEY_FILES.flat_map { |pattern| Dir.glob(pattern, base: root).sort }
  puts NfcxxMrbbc.inputs_digest([], files.uniq)
  exit
end

cc = ENV.fetch('CC', 'cc')
cc_version = begin
  Open3.capture2e(cc, '--version')[0].lines.first.to_s.chomp
rescue SystemCallError
  ''
end
# what the build of HELPER depends on besides its input files
settings = lambda do |helper|
  ["helper #{helper.name}", "build #{helper.build.join(' ')}", "status #{helper.status}",
   "value #{ENV.fetch('MRBBC_VALUE', '8')}", "cc #{cc}", "cc-version #{cc_version}", "rt-cflags #{ENV.fetch('RT_CFLAGS', '')}",
   "qbe #{NfcxxMrbbc.stamp_name(ScriptWorldMrbbcBuild.qbe)}", "lower #{NfcxxMrbbc.stamp_name(ScriptWorldMrbbcBuild.lower)}",
   "onigmo #{ENV.fetch('MRBBC_ONIGMO_DIR', '')}"]
end
# the stamp's inputs: files of the repository (gems installed under it excluded: Gemfile.lock stands for them) and the QBE and
# lowerer executables wherever they are
stamp_inputs = lambda do |paths|
  tools = [ScriptWorldMrbbcBuild.qbe, ScriptWorldMrbbcBuild.lower].map { |p| NfcxxMrbbc.stamp_name(p) }
  paths.map { |p| NfcxxMrbbc.stamp_name(p) }.uniq.select do |name|
    tools.include?(name) || (!name.start_with?('/') && !name.match?(%r{\A(?:vendor|\.bundle)/|/gems/}) && File.file?(File.join(root, name)))
  end
end

stale = []
targets.each do |target|
  helper = NfcxxMrbbc::BUILDS.fetch(target)
  exe = File.join(output, target)
  if mode != :force && NfcxxMrbbc.up_to_date!(exe, settings.call(helper))
    puts exe
    next
  end
  if mode == :check
    stale << target
    next
  end
  inputs = helper.stale + helper.build
  built = ScriptWorldMrbbcBuild.build(sources: helper.build.map { |path| File.join(root, path) }, output: exe,
                                      return_status: helper.status, inputs: inputs)
  inputs += $LOADED_FEATURES + [File.expand_path(__FILE__)] +
            NfcxxMrbbc::TOOLCHAIN_EXTRA.flat_map { |pattern| Dir.glob(pattern, base: root) }
  NfcxxMrbbc.write_stamp(exe, settings.call(helper), stamp_inputs.call(inputs))
  puts built
end
abort "setup-mrbbc-scripts: missing or stale: #{stale.join(' ')}" unless stale.empty?
