#!/usr/bin/env ruby
# Build a driver CLI as a standalone executable through mrbbc -> Path B -> QBE.
# Usage: ruby scripts/setup-mrbbc-scripts.rb [--script=nfcxx-state-records|nfcxx-emit-hip] [OUTPUT_DIR]
require 'optparse'
require_relative '../bc2cpp/tools/script_world/mrbbc_build'

target = 'nfcxx-state-records'
parser = OptionParser.new do |opts|
  opts.banner = 'usage: setup-mrbbc-scripts.rb [--script=NAME] [OUTPUT_DIR]'
  opts.on('--script=NAME', %w[nfcxx-state-records nfcxx-emit-hip]) { |name| target = name }
end
begin
  parser.parse!
rescue OptionParser::ParseError => e
  abort e.message
end
abort parser.to_s if ARGV.size > 1
root = File.expand_path('..', __dir__)
output = File.expand_path(ARGV.fetch(0, File.join(root, 'build/mrbbc-scripts')))
sources = target == 'nfcxx-state-records' ? %w[nfcxx-state.rb nfcxx-state-records-main.rb] :
                                          %w[nfcxx-emit-hip-core.rb nfcxx-emit-hip-main.rb]
puts ScriptWorldMrbbcBuild.build(sources: sources.map { |name| File.join(root, 'scripts', name) },
                                output: File.join(output, target), return_status: target == 'nfcxx-emit-hip')
