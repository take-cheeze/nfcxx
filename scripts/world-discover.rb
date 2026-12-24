#!/usr/bin/env ruby
# frozen_string_literal: true
require 'optparse'
require 'json'
require 'rbconfig'
options = { entry: 'config/environment.rb' }
parser = OptionParser.new do |p|
  p.banner = 'usage: ruby scripts/world-discover.rb --root DIR --output FILE [--entry FILE] [--pin COMMIT] [--overlay DIR] [--probe FILE]'
  p.on('--root DIR') { |value| options[:root] = value }
  p.on('--output FILE') { |value| options[:output] = value }
  p.on('--entry FILE') { |value| options[:entry] = value }
  p.on('--pin COMMIT') { |value| options[:pin] = value }
  p.on('--overlay DIR') { |value| options[:overlay] = value }
  p.on('--probe FILE', 'after the entry, run FILE too (a request to the booted application) and record what it compiles') { |value| options[:probe] = value }
end
begin
  parser.parse!
  raise OptionParser::InvalidArgument, 'provide --root and --output, with no positional arguments' unless options[:root] && options[:output] && ARGV.empty?

rescue OptionParser::ParseError, ArgumentError => error
  warn "world-discover: #{error.message}"
  warn parser
  exit 2
end
options[:root] = File.expand_path(options[:root])
options[:output] = File.expand_path(options[:output])
options[:overlay] = File.expand_path(options[:overlay]) if options[:overlay]
options[:probe] = File.expand_path(options[:probe]) if options[:probe]
# Bundler may re-exec its entry script to select the locked Bundler version. Keep configuration outside ARGV so a
# restart of the worker records the same world and the application sees no discovery-specific command-line flags.
exec({ 'NFCXX_WORLD_DISCOVERY_CONFIG' => JSON.generate(options) }, RbConfig.ruby,
     File.expand_path('../tools/world/discover_entry.rb', __dir__))
