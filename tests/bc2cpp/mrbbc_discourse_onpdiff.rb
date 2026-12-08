#!/usr/bin/env ruby
# Pinned Discourse lib/onpdiff.rb (tests/mrbbc/discourse/upstream, checked against manifest.json), compiled whole and
# unchanged through mrbbc: no method is extracted or adapted, and it has no external dependencies. The CRuby reference
# requires the same file. Each case runs in three value layouts with default and stress GC and must match CRuby byte for
# byte.
require 'digest'
require 'json'
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
fixtures = File.join(root, 'tests/mrbbc/discourse')
upstream = File.join(fixtures, 'upstream')
manifest = JSON.parse(File.read(File.join(upstream, 'manifest.json')))
raise 'Discourse fixture pin is stale' unless manifest.fetch('pin') == File.read(File.join(root, 'worlds/discourse/PIN')).strip

onpdiff_path = File.join(upstream, 'onpdiff.rb')
raise 'onpdiff.rb snapshot changed' unless Digest::SHA256.file(onpdiff_path).hexdigest == manifest.fetch('files').fetch('onpdiff.rb')
if ENV['DISCOURSE_CHECKOUT']
  actual = File.join(ENV.fetch('DISCOURSE_CHECKOUT'), 'lib', 'onpdiff.rb')
  raise 'upstream differs: onpdiff.rb' unless File.binread(actual) == File.binread(onpdiff_path)
end
entry = File.join(fixtures, 'onpdiff_entry.rb')

cases = [
  ['diff', '', ''],
  ['diff', 'a|b|c', 'a|b|c'],
  ['diff', '', 'x|y'],
  ['diff', 'x|y', ''],
  ['diff', 'a|b|c|d', 'a|x|c|y|d'],
  ['diff', '1|2|3|4|5|6', '0|2|4|6|7'],
  ['short_diff', 'a|b|c|d|e', 'a|x|y|d|z'],
  ['short_diff', 'alpha|beta|gamma', 'beta|gamma|delta'],
  ['paragraph_diff', "h1|p1|p2|p3|h2", "h1|p1|p2b|p3|h2"],
  ['paragraph_diff', "a|b|c|d|e|f", "a|x|y|e|f"],
  ['budget', 'a|b|c', 'd|e|f', '0'],
  ['budget', 'a|b|c|d', 'a|x|c|y', '10']
]

checks = 0
Dir.mktmpdir('mrbbc-discourse-onpdiff') do |dir|
  reference = File.join(dir, 'reference.rb')
  File.write(reference, "require #{onpdiff_path.inspect}\n#{File.read(entry)}")
  expected = cases.map do |args|
    out, err, status = Open3.capture3({ 'LANG' => 'C.UTF-8' }, RbConfig.ruby, reference, *args)
    raise "reference failed for #{args.inspect}: #{err}" unless status.success? && err.empty?
    out.b
  end

  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [onpdiff_path, entry], output: File.join(dir, "onpdiff-#{value}"), value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |args, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, *args)
        raise "onpdiff #{args.inspect} layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless
          status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
  end
end
puts "Discourse ONPDiff: #{cases.size} cases, #{checks} differential checks passed " \
     '(whole file, 3 layouts, default/stress GC)'
