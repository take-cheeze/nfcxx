#!/usr/bin/env ruby
# Pinned Discourse lib/browser_detection.rb and lib/content_buffer.rb (tests/mrbbc/discourse/upstream, checked against
# manifest.json), each compiled whole and unchanged through mrbbc: no method is extracted or adapted, and they have no
# external dependencies. The CRuby reference requires the same two files. Each case runs in three value layouts with
# default and stress GC and must match CRuby byte for byte.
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
files = %w[browser_detection.rb content_buffer.rb].map do |name|
  path = File.join(upstream, name)
  raise "#{name} snapshot changed" unless Digest::SHA256.file(path).hexdigest == manifest.fetch('files').fetch(name)
  if ENV['DISCOURSE_CHECKOUT']
    actual = File.join(ENV.fetch('DISCOURSE_CHECKOUT'), 'lib', name)
    raise "upstream differs: #{name}" unless File.binread(actual) == File.binread(path)
  end
  path
end
entry = File.join(fixtures, 'utils_entry.rb')

user_agents = [
  '__NIL__',
  '',
  'Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120.0.0.0 Safari/537.36 Edg/120.0.0.0',
  'Mozilla/5.0 (Macintosh; Intel Mac OS X 14_0) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120.0.0.0 Safari/537.36 OPR/106.0.0.0',
  'Mozilla/5.0 (Linux; Android 13; SM-S918B) AppleWebKit/537.36 (KHTML, like Gecko) SamsungBrowser/23.0 Chrome/115.0.0.0 Mobile Safari/537.36',
  'Mozilla/5.0 (Linux; U; Android 11; en-US) AppleWebKit/537.36 UCBrowser/13.4.0.1306 Mobile Safari/537.36',
  'Mozilla/5.0 (Linux; Android 12) AppleWebKit/537.36 MQQBrowser/13.2 Chrome/100.0 Mobile Safari/537.36',
  'Mozilla/5.0 (Linux; Android 10) AppleWebKit/537.36 BIDUBrowser/12.0 Mobile Safari/537.36',
  'Mozilla/5.0 (Mobile; LYF/F271i/LYF_F271i-000-01-20-020519; Android; rv:48.0) Gecko/48.0 Firefox/48.0 KAIOS/2.5',
  'Mozilla/5.0 (Windows NT 6.1; WOW64; Trident/7.0; rv:11.0) like Gecko',
  'Mozilla/5.0 (iPhone; CPU iPhone OS 17_0 like Mac OS X) AppleWebKit/605.1.15 (KHTML, like Gecko) FxiOS/121.0 Mobile/15E148 Safari/605.1.15',
  'Mozilla/5.0 (iPad; CPU OS 17_0 like Mac OS X) AppleWebKit/605.1.15 (KHTML, like Gecko) CriOS/120.0.6099.119 Mobile/15E148 Safari/604.1',
  'Mozilla/5.0 (Linux; U; Android 4.4.2; en-us) AppleWebKit/534.30 (KHTML, like Gecko) Version/4.0 Mobile Safari/534.30',
  'Mozilla/5.0 (Macintosh; Intel Mac OS X 14_0) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/17.0 Safari/605.1.15',
  'DiscourseHub/1.0 (iOS)',
  'Mozilla/5.0 (X11; CrOS x86_64 14541.0.0) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120.0.0.0 Safari/537.36',
  'Mozilla/5.0 (X11; Linux x86_64; rv:121.0) Gecko/20100101 Firefox/121.0',
  'Mozilla/5.0 (iPod touch; CPU iPhone OS 15_0 like Mac OS X) AppleWebKit/605.1.15 Mobile/15E148',
  'CustomBot/1.0'
]

cases = user_agents.map { |ua| ['detect', ua] }
cases << ['buffer_ops', "hello world\nsecond line\nthird line", 'del:0,5:0,11', 'ins:0,5: there']
cases << ['buffer_ops', "alpha\nbeta\ngamma\ndelta", 'del:0,2:1,2']
cases << ['buffer_ops', "first\nlast", "ins:0,5:\nmid1\nmid2\n"]
cases << ['buffer_ops', "one line", 'ins:0,0:prefix ', 'ins:0,15: suffix', 'del:0,0:0,7']

checks = 0
Dir.mktmpdir('mrbbc-discourse-utils') do |dir|
  reference = File.join(dir, 'reference.rb')
  File.write(reference, "#{files.map { |p| "require #{p.inspect}" }.join("\n")}\n#{File.read(entry)}")
  expected = cases.map do |args|
    out, err, status = Open3.capture3({ 'LANG' => 'C.UTF-8' }, RbConfig.ruby, reference, *args)
    raise "reference failed for #{args.inspect}: #{err}" unless status.success? && err.empty?
    out.b
  end

  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [*files, entry], output: File.join(dir, "utils-#{value}"), value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |args, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, *args)
        raise "utils #{args.inspect} layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless
          status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
  end
end
puts "Discourse BrowserDetection and ContentBuffer: #{cases.size} cases, #{checks} differential checks passed " \
     '(2 whole files, 3 layouts, default/stress GC)'
