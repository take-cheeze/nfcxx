#!/usr/bin/env ruby
# Build the driver's compiled helpers (scripts/nfcxx-mrbbc.rb, HELPER_LIST) as standalone executables through
# mrbbc -> Path B -> tools/pathb-cg, into build/mrbbc-scripts, each with its stamp (NAME.stamp: the build's inputs and their digest, which
# the driver's freshness check reads). Runs under bundle exec (bc2cpp needs the Gemfile's prism); scripts/setup-mrbbc-scripts.sh
# checks the prerequisites first and is the usual way in.
#
# Usage: ruby scripts/setup-mrbbc-scripts.rb [--script=NAME... | --all | --mrb-scripts] [--check | --force] [--jobs=N] [OUTPUT_DIR]
#   (default: --script=nfcxx-state-records; --script repeats; --mrb-scripts builds scripts/mrb.rb's MRB_SCRIPT_LIST; given
#   together, they add up). A helper whose stamp's digest matches the current inputs and settings is not
#   rebuilt: its time is refreshed. --check builds nothing and fails when a helper would be built (no bundler needed).
#   --force rebuilds regardless. --cache-key prints a digest of every file the helpers can be built from (CI cache keys).
#   --jobs=N builds up to N helpers at once, each in a process of its own (default: MRBBC_SCRIPTS_JOBS, else the number of
#   processors): a build runs its steps one after another, each on one core. The paths are printed in the order given.
#   MRBBC_KEEP_IR=1 keeps each built helper's Path B IR next to it (NAME.ir), for reading what a rule made of the code.
require 'etc'
require 'optparse'
require_relative 'nfcxx-mrbbc-build'

# a superset of what any helper's build reads (the stamp has the exact list): the cache key of build/mrbbc-scripts in CI
CACHE_KEY_FILES = %w[bc2cpp/tools/bc2cpp/**/*.rb bc2cpp/tools/mrbc_rb/**/*.rb bc2cpp/tools/script_world/*.rb tools/mrbbc/* tools/pathb-cg/* scripts/mrbbc-codegen
                     tests/mrbbc/runtime/*.{c,h,inc} tests/mrbbc/runtime/naraku.sh scripts/nfcxx-mrbbc.rb scripts/nfcxx-mrbbc-build.rb
                     scripts/setup-mrbbc-scripts.rb scripts/setup-mrbbc-scripts.sh scripts/setup-mrbbc.sh scripts/pathb-*.rb tools/pathb-cg/*
                     Gemfile.lock].freeze

targets = []
mode = :build
jobs = Integer(ENV.fetch('MRBBC_SCRIPTS_JOBS', ''), exception: false) || Etc.nprocessors
parser = OptionParser.new do |opts|
  opts.banner = 'usage: setup-mrbbc-scripts.rb [--script=NAME... | --all | --mrb-scripts] [--check | --force | --cache-key] ' \
                '[--jobs=N] [OUTPUT_DIR]'
  opts.on('--script=NAME', NfcxxMrbbc::BUILDS.keys) { |name| targets << name }
  opts.on('--all', 'every helper that the driver runs, and the linker') { targets.concat(NfcxxMrbbc::HELPERS.keys + NfcxxMrbbc::DRIVER_SCRIPTS + [NfcxxMrbbc::DEFAULT_LINKER]) }
  opts.on('--mrb-scripts', 'every script of scripts/mrb.rb') { targets.concat(NfcxxMrbbc::MRB_SCRIPT_LIST.map(&:name)) }
  opts.on('--check', 'build nothing; fail when a helper is missing or stale') { mode = :check }
  opts.on('--force', 'rebuild even when the stamp says the inputs are unchanged') { mode = :force }
  opts.on('--cache-key', 'print a digest of every file the helpers are built from') { mode = :cache_key }
  opts.on('--jobs=N', Integer, 'build up to N helpers at once (default: the number of processors)') { |n| jobs = n }
end
begin
  parser.parse!
rescue OptionParser::ParseError => e
  abort e.message
end
abort parser.to_s if ARGV.size > 1
targets = targets.empty? ? ['nfcxx-state-records'] : targets.uniq
root = NfcxxMrbbc::ROOT
output = File.expand_path(ARGV.fetch(0, File.join(root, 'build/mrbbc-scripts')))

if mode == :cache_key
  files = NfcxxMrbbc::BUILDS.values.flat_map { |h| h.build + h.stale } +
          CACHE_KEY_FILES.flat_map { |pattern| Dir.glob(pattern, base: root).sort }
  puts NfcxxMrbbc.inputs_digest([], files.uniq)
  exit
end

# what the build of HELPER depends on besides its input files
settings = lambda do |helper|
  NfcxxMrbbcBuild.settings(["helper #{helper.name}", "build #{helper.build.join(' ')}", "status #{helper.status}",
                            *("type-flow-in #{helper.type_flow}" if helper.type_flow),
                            *("no-flt-inline" unless helper.float_inline),
                            *("threads" if NfcxxMrbbcBuild.threads?(helper))],
                           runtime: NfcxxMrbbcBuild.runtime(helper))
end

# [exe, helper] per target, in order: helper nil when EXE is up to date (its time is then refreshed), else the build to make
plan = lambda do
  targets.map do |target|
    helper = NfcxxMrbbc::BUILDS.fetch(target)
    exe = File.join(output, target)
    [exe, mode != :force && NfcxxMrbbc.up_to_date!(exe, settings.call(helper)) ? nil : helper]
  end
end

builds = plan.call
if mode == :check
  builds.each { |exe, helper| puts exe unless helper }
  stale = builds.select { |_, helper| helper }.map { |exe, _| File.basename(exe) }
  abort "setup-mrbbc-scripts: missing or stale: #{stale.join(' ')}" unless stale.empty?
  exit
end

if builds.any? { |_, helper| helper }
  # What a build makes first when it is missing or out of date, made once before any build: the lowerer (scripts/setup-mrbbc.sh)
  # and Onigmo, which builds running at once must not both write. Either one remade is an input of every stamp, so the helpers
  # are checked again. (The runtime's objects are safe to share: MrbbcRuntimeCache locks each.)
  ScriptWorldMrbbcBuild.ensure_lower
  ScriptWorldMrbbcBuild.capture(File.join(root, 'tests/mrbbc/runtime/naraku.sh'))
  builds = plan.call
end

build = lambda do |exe, helper|
  NfcxxMrbbcBuild.build(exe, sources: helper.build.map { |path| File.join(root, path) }, settings: settings.call(helper),
                        return_status: helper.status, inputs: helper.stale + helper.build + [File.expand_path(__FILE__)],
                        runtime: NfcxxMrbbcBuild.runtime(helper), core_consts: NfcxxMrbbcBuild::CORE_CONSTS,
                        extra_c: helper.natives ? [File.join(root, "#{helper.natives}.c")] : [],
                        module_natives: helper.natives && File.join(root, "#{helper.natives}.natives"),
                        type_flow_in: helper.type_flow, float_inline: helper.float_inline,
                        threads: NfcxxMrbbcBuild.threads?(helper),
                        ir_output: ("#{exe}.ir" if ENV['MRBBC_KEEP_IR']))
end

if [jobs, builds.count { |_, helper| helper }].min <= 1
  builds.each { |exe, helper| puts helper ? build.call(exe, helper) : exe }
  exit
end

# Each build in a process of its own, forked from this one: its stamp lists the files this process had loaded and those its
# own build loaded (NfcxxMrbbcBuild.build adds $LOADED_FEATURES), as when the builds run one after another here. A failed
# build (its error is its own) stops those not yet started.
done = builds.map { |_, helper| helper.nil? }
printed = 0
flush = lambda do
  while printed < builds.size && done[printed]
    puts builds[printed][0]
    printed += 1
  end
  $stdout.flush
end
running = {}
failed = false
reap = lambda do
  pid, status = Process.wait2
  index = running.delete(pid)
  status.success? ? done[index] = true : failed = true
end
builds.each_with_index do |(exe, helper), index|
  next unless helper

  reap.call while running.size >= jobs
  break if failed

  flush.call
  $stderr.flush
  running[fork { build.call(exe, helper) }] = index
end
reap.call until running.empty?
exit 1 if failed
flush.call
