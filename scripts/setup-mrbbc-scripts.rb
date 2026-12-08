#!/usr/bin/env ruby
# Build the driver's compiled helpers (scripts/nfcxx-mrbbc.rb, HELPER_LIST) as standalone executables through
# mrbbc -> Path B -> QBE, into build/mrbbc-scripts.
# Usage: ruby scripts/setup-mrbbc-scripts.rb [--script=NAME | --all] [OUTPUT_DIR]   (default: --script=nfcxx-state-records)
require 'optparse'
require_relative '../bc2cpp/tools/script_world/mrbbc_build'
require_relative 'nfcxx-mrbbc'

targets = ['nfcxx-state-records']
parser = OptionParser.new do |opts|
  opts.banner = 'usage: setup-mrbbc-scripts.rb [--script=NAME | --all] [OUTPUT_DIR]'
  opts.on('--script=NAME', NfcxxMrbbc::HELPERS.keys) { |name| targets = [name] }
  opts.on('--all', 'every helper') { targets = NfcxxMrbbc::HELPERS.keys }
end
begin
  parser.parse!
rescue OptionParser::ParseError => e
  abort e.message
end
abort parser.to_s if ARGV.size > 1
root = File.expand_path('..', __dir__)
output = File.expand_path(ARGV.fetch(0, File.join(root, 'build/mrbbc-scripts')))
targets.each do |target|
  helper = NfcxxMrbbc::HELPERS.fetch(target)
  puts ScriptWorldMrbbcBuild.build(sources: helper.build.map { |path| File.join(root, path) },
                                  output: File.join(output, target), return_status: helper.status)
end
