#!/usr/bin/env ruby
# Build a driver CLI as a standalone executable through mrbbc -> Path B -> QBE.
# Usage: ruby scripts/setup-mrbbc-scripts.rb [--script=nfcxx-state-records|nfcxx-emit-hip|nfcxx-sanitize] [OUTPUT_DIR]
require 'optparse'
require_relative '../bc2cpp/tools/script_world/mrbbc_build'

target = 'nfcxx-state-records'
parser = OptionParser.new do |opts|
  opts.banner = 'usage: setup-mrbbc-scripts.rb [--script=NAME] [OUTPUT_DIR]'
  opts.on('--script=NAME', %w[nfcxx-state-records nfcxx-emit-hip nfcxx-sanitize]) { |name| target = name }
end
begin
  parser.parse!
rescue OptionParser::ParseError => e
  abort e.message
end
abort parser.to_s if ARGV.size > 1
root = File.expand_path('..', __dir__)
output = File.expand_path(ARGV.fetch(0, File.join(root, 'build/mrbbc-scripts')))
sources = case target
          when 'nfcxx-state-records' then %w[nfcxx-state.rb nfcxx-state-records-main.rb]
          when 'nfcxx-emit-hip' then %w[nfcxx-emit-hip-core.rb nfcxx-emit-hip-main.rb]
          when 'nfcxx-sanitize' then %w[nfcxx-sanitize-core.rb nfcxx-sanitize-main.rb]
          end
puts ScriptWorldMrbbcBuild.build(sources: sources.map { |name| File.join(root, 'scripts', name) },
                                output: File.join(output, target), return_status: target != 'nfcxx-state-records')
