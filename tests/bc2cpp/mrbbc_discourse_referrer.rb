#!/usr/bin/env ruby
# Pinned referrer assembly/truncation with explicit parsed-URI and normalized-host boundaries.
require 'digest'
require 'json'
require 'open3'
require 'prism'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
fixtures = File.join(root, 'tests/mrbbc/discourse')
snapshot = File.join(fixtures, 'upstream/browser_pageview_event_url_normalizer.rb')
manifest = JSON.parse(File.read(File.join(fixtures, 'upstream/manifest.json')))
raise 'Discourse pin changed' unless manifest.fetch('pin') == File.read(File.join(root, 'worlds/discourse/PIN')).strip
raise 'referrer snapshot changed' unless Digest::SHA256.file(snapshot).hexdigest == manifest.fetch('files').fetch(File.basename(snapshot))
if ENV['DISCOURSE_CHECKOUT']
  raise 'upstream referrer source differs' unless File.binread(File.join(ENV.fetch('DISCOURSE_CHECKOUT'), 'lib/browser_pageview_event_url_normalizer.rb')) == File.binread(snapshot)
end
parsed = Prism.parse(File.read(snapshot))
raise 'referrer snapshot did not parse' unless parsed.success?
definitions = {}
constants = {}
queue = [parsed.value]
until queue.empty?
  node = queue.shift
  definitions[node.name] = node.location.slice if node.is_a?(Prism::DefNode)
  constants[node.name] = node.location.slice if node.is_a?(Prism::ConstantWriteNode)
  queue.concat(node.compact_child_nodes)
end
tracking = constants.fetch(:TRACKING_PARAMS)
raise 'unexpected tracking constant shape' unless tracking.start_with?('TRACKING_PARAMS = ') && tracking.end_with?('.to_set.freeze')
native = "class BrowserPageviewEventUrlNormalizer\n" + constants.fetch(:MAX_LENGTH) + "\n"
native << tracking.sub('TRACKING_PARAMS = ', 'TRACKING_PARAMS = FixtureSet.new(').sub('.to_set.freeze', ').freeze') << "\n"
%i[normalize_referrer filter_query normalized_path].each { |name| native << definitions.fetch(name) << "\n" }
native << "end\nMAX_LENGTH = BrowserPageviewEventUrlNormalizer::MAX_LENGTH\n"
native << "TRACKING_PARAMS = BrowserPageviewEventUrlNormalizer::TRACKING_PARAMS\n"
boundaries = <<~'RUBY_SOURCE'
  class FixtureReferrerUri
    def initialize(host, path, query)
      @host = host
      @path = path
      @query = fixture_query(query)
    end
    def host
      @host
    end
    def path
      @path
    end
    def query
      @query
    end
  end
  class FixtureReferrerHost
    def initialize(value)
      @value = value
    end
    def blank?
      @value.nil? || @value.empty? || /\A[[:space:]]*\z/.match?(@value)
    end
    def to_s
      @value.to_s
    end
  end
  class BrowserPageviewEventUrlNormalizer
    def self.parse_uri(raw)
      return nil if raw == "invalid"
      FixtureReferrerUri.new(ARGV[1], ARGV[2], ARGV[3])
    end
    def self.normalize_host(host)
      FixtureReferrerHost.new(host)
    end
  end
RUBY_SOURCE
entry = <<~'RUBY_SOURCE'
  value = BrowserPageviewEventUrlNormalizer.normalize_referrer(ARGV[0])
  $stdout.write(value.nil? ? "<nil>" : value)
  0
RUBY_SOURCE
cases = [
  ['invalid'], ['parsed'], ['parsed', ''], ['parsed', " \t"],
  ['parsed', 'example.com'], ['parsed', 'example.com', '/'],
  ['parsed', 'example.com', '/topics///', 'utm_source=x&id=42'],
  ['parsed', 'example.com', '/日本語///', 'q=日本語&fbclid=x'],
  ['parsed', 'example.com', '/encoded%2F///', 'token=a=b=c&q=a%20b&x=+'],
  ['parsed', 'example.com', 'relative///', 'utm_source=x'],
  ['parsed', 'xn--example.test', '/a', 'UTM_source=keep&utm_source=drop']
]
# Host is one byte, leaving 1,999 bytes for path/query. Exercise every truncation point of 2/3/4-byte characters.
['é', '日', '😀'].each do |character|
  (0..character.bytesize).each do |offset|
    cases << ['parsed', 'h', 'a' * (1999 - offset) + character + 'tail']
    cases << ['parsed', 'h', '', 'a' * (1998 - offset) + character + 'tail']
  end
end
[1998, 1999, 2000, 2001].each { |length| cases << ['parsed', 'h', 'a' * length] }
checks = 0
Dir.mktmpdir('mrbbc-discourse-referrer') do |dir|
  reference = File.join(dir, 'reference.rb')
  File.write(reference, "require #{File.join(fixtures, 'support.rb').dump}\nrequire #{snapshot.dump}\n" + boundaries + entry)
  program = File.join(dir, 'native.rb')
  File.write(program, File.read(File.join(fixtures, 'native_support.rb')) + native + boundaries + entry)
  expected = cases.map do |args|
    out, err, status = Open3.capture3(RbConfig.ruby, reference, *args)
    raise "referrer reference failed: #{err}" unless status.success? && err.empty?
    raise 'referrer oracle exceeded byte limit' unless out.bytesize <= 2000
    raise 'referrer oracle returned invalid UTF-8' unless out.dup.force_encoding('UTF-8').valid_encoding?
    out.b
  end
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [program], output: File.join(dir, "referrer-#{value}"), return_status: true, value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |args, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, *args)
        raise "referrer #{index} layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
  end
end
puts "Discourse referrer assembly: #{cases.size} cases, #{checks} differential checks passed"
