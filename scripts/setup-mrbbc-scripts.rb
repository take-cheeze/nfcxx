#!/usr/bin/env ruby
# Build nfcxx's Ruby as standalone executables through mrbbc -> Path B -> QBE, into build/mrbbc-scripts (or OUTPUT_DIR):
#   the driver helpers (nfcxx-state-records, nfcxx-emit-hip, nfcxx-sanitize; their entries are the *-main.rb adapters), and
#   the whole scripts that scripts/mrb.rb runs natively in place of the mruby interpreter (NfcxxMrbbc::SCRIPTS: pathb-qbe-emit
#   and the others; each script's closing statements become `main(ARGV)`, whose Integer is the exit status).
# Usage: ruby scripts/setup-mrbbc-scripts.rb [--script=NAME]... [--all] [OUTPUT_DIR]   (no --script: nfcxx-state-records)
# Needs QBE (scripts/setup-qbe.sh), libuv's development files and the Gemfile's Prism (bc2cpp's Ruby emitter).
require 'optparse'
require 'tmpdir'
require_relative '../bc2cpp/tools/script_world/mrbbc_build'
require_relative 'nfcxx-mrbbc'

HELPER_SOURCES = {
  'nfcxx-state-records' => %w[nfcxx-state.rb nfcxx-state-records-main.rb],
  'nfcxx-emit-hip' => %w[nfcxx-emit-hip-core.rb nfcxx-emit-hip-main.rb],
  'nfcxx-sanitize' => %w[nfcxx-sanitize-core.rb nfcxx-sanitize-main.rb]
}.freeze
names = HELPER_SOURCES.keys + NfcxxMrbbc::SCRIPTS.keys

targets = []
parser = OptionParser.new do |opts|
  opts.banner = 'usage: setup-mrbbc-scripts.rb [--script=NAME]... [--all] [OUTPUT_DIR]'
  opts.on('--script=NAME', names) { |name| targets << name }
  opts.on('--all', 'every helper and every native script') { targets.concat(names) }
end
begin
  parser.parse!
rescue OptionParser::ParseError => e
  abort "#{e.message}\n#{parser}\nnames: #{names.join(' ')}"
end
abort parser.to_s if ARGV.size > 1
targets = ['nfcxx-state-records'] if targets.empty?
root = File.expand_path('..', __dir__)
output = File.expand_path(ARGV.fetch(0, File.join(root, 'build/mrbbc-scripts')))
targets.uniq.each do |target|
  if (sources = HELPER_SOURCES[target])
    puts ScriptWorldMrbbcBuild.build(sources: sources.map { |name| File.join(root, 'scripts', name) },
                                    output: File.join(output, target), return_status: target != 'nfcxx-state-records')
    next
  end
  script = File.join(root, 'scripts', "#{target}.rb")
  source = File.read(script)
  tail = NfcxxMrbbc::SCRIPTS.fetch(target)
  abort "#{script} no longer ends with its tail #{tail.inspect} (scripts/nfcxx-mrbbc.rb, SCRIPTS)" unless source.end_with?(tail)
  Dir.mktmpdir("mrbbc-#{target}-") do |dir|
    # the file keeps the script's name: bc2cpp names the program's symbol after it
    program = File.join(dir, "#{target}.rb")
    File.write(program, source.delete_suffix(tail) + "\nmain(ARGV)\n")
    puts ScriptWorldMrbbcBuild.build(sources: [program], output: File.join(output, target), return_status: true)
  end
end
