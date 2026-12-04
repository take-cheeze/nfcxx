#!/usr/bin/env ruby
# Pinned Discourse lib/color_math.rb, lib/base62.rb and lib/gaps.rb (tests/mrbbc/discourse/upstream, checked against
# manifest.json), each compiled whole and unchanged through mrbbc: no method is extracted or adapted, and they have no
# dependency to stand in for. The CRuby reference requires the same three files. tests/mrbbc/discourse/numeric_entry.rb
# calls every method of ColorMath and ColorMath::Converters, Base62.encode/decode (and the KEYS_HASH the module body builds
# with each_char.with_index.to_h) and Gaps (initialize, find_gaps, before, after, empty?), and writes a typed,
# length-prefixed result. Each case runs in three value layouts with default and stress GC and must match CRuby byte for byte.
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
files = %w[color_math.rb base62.rb gaps.rb].map do |name|
  path = File.join(upstream, name)
  raise "#{name} snapshot changed" unless Digest::SHA256.file(path).hexdigest == manifest.fetch('files').fetch(name)
  if ENV['DISCOURSE_CHECKOUT']
    actual = File.join(ENV.fetch('DISCOURSE_CHECKOUT'), 'lib', name)
    raise "upstream differs: #{name}" unless File.binread(actual) == File.binread(path)
  end
  path
end
entry = File.join(fixtures, 'numeric_entry.rb')

colors = %w[000000 ffffff 336699 ff8800 f80 FFF 0a0 abcdef ABCDEF 808080 010203 fefefe e45735 919191 0088cc]
cases = []
colors.each { |c| cases << ['brightness', c] }
%w[000000 ffffff 336699 0a0 e45735 7f7f7f 040404 0b0b0b].each { |c| cases << ['luminance', c] }
[%w[000000 ffffff], %w[ffffff 000000], %w[336699 ffffff], %w[777 fff], %w[e45735 e45735], %w[0088cc 222222]].each do |a, b|
  cases << ['contrast', a, b]
end
[['336699', '0.3'], ['336699', '-0.3'], ['ffffff', '-0.5'], ['000000', '0.5'], ['808080', '0'], ['e45735', '1'],
 ['e45735', '-1'], ['0a0', '0.25'], ['abc', '-0.75']].each { |c, adj| cases << ['scale', c, adj] }
[%w[336699 ffffff 0.5 -0.5], %w[ffffff 336699 0.5 -0.5], %w[222222 222222 0.4 -0.4], %w[f80 000 0.2 -0.6]].each do |args|
  cases << ['diff', *args]
end
%w[00ff00 Ab09fF zzzzzz -f-f-f 1 12345 1234567].each { |c| cases << ['hex_to_rgb', c] }
['0,0,0', '255,255,255', '1,2,255', '16,15,160', '300,0,0', '-15,7,8'].each { |rgb| cases << ['rgb_to_hex', rgb] }
[%w[0 0 0], %w[255 255 255], %w[255 0 0], %w[0 255 0], %w[0 0 255], %w[10 200 30], %w[51 102 153], %w[200 200 10],
 %w[128 0 128], %w[1 2 3]].each { |rgb| cases << ['rgb_to_hsl', *rgb] }
[%w[0 0 0], %w[0 0 100], %w[120 50 50], %w[210 50 40], %w[359 100 50], %w[60 100 25], %w[300 20 80]].each do |hsl|
  cases << ['hsl_to_rgb', *hsl]
end
[%w[210.5 49.5 40.25], %w[0 0 37.5]].each { |hsl| cases << ['hsl_to_rgb_f', *hsl] }
[%w[0.2 0.8 -0.5], %w[0.2 0.8 1.5], %w[0.2 0.8 0.1], %w[0.2 0.8 0.4], %w[0.2 0.8 0.6], %w[0.2 0.8 0.9]].each do |pqt|
  cases << ['hue', *pqt]
end
%w[0 1 9 10 61 62 63 3843 3844 123456789 -1 -62 9223372036854775807].each { |n| cases << ['encode', n] }
[%w[2 64], %w[62 11], %w[10 30]].each { |b, e| cases << ['encode_pow', b, e] }
%w[0 1 a Z 10 zz ZZ 8m0Kx 0000z abcXYZ AzL8n0Y58m7 ZZZZZZZZZZZ zzzzzzzzzzzz LygHa16AHYG].each { |s| cases << ['decode', s] }
%w[0 7 62 3844 99999 4611686018427387904].each { |n| cases << ['round_trip', n] }
cases << ['keys']
[['1,5,9', '1,2,3,5,6,9,10'], ['1,2,3', '1,2,3'], ['', '1,2,3'], ['~', '1,2'], ['1,2', '~'], ['3', '1,2,3,4'],
 ['1', '1,2,3'], ['2,4', '1,2,3,4,5'], ['7', '1,2,3'], ['1,9', '1,2,3'], ['', ''], ['5,6', '5,6,7,8']].each do |s, o|
  cases << ['gaps', s, o]
end

checks = 0
Dir.mktmpdir('mrbbc-discourse-numeric') do |dir|
  reference = File.join(dir, 'numeric-reference.rb')
  File.write(reference, files.map { |f| "require #{f.dump}\n" }.join + File.read(entry))
  expected = cases.map do |args|
    out, err, status = Open3.capture3({ 'LANG' => 'C.UTF-8', 'LC_ALL' => 'C.UTF-8' }, RbConfig.ruby, reference, *args)
    raise "reference failed for #{args.inspect}: #{err}" unless status.success? && err.empty?
    out.b
  end
  raise 'a reference call is unknown' if expected.include?('s12:unknown call')
  program = File.join(dir, 'numeric-native.rb')
  File.write(program, files.map { |f| File.read(f) + "\n" }.join + File.read(entry))
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [program], output: File.join(dir, "numeric-#{value}"), return_status: true,
                                      value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |args, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, *args)
        raise "#{args.inspect} layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}\n--- CRuby\n#{expected[index]}" unless
          status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
  end
end
puts "Discourse ColorMath, Base62 and Gaps: #{cases.size} cases, #{checks} differential checks passed " \
     '(3 whole files, 3 layouts, default/stress GC)'
