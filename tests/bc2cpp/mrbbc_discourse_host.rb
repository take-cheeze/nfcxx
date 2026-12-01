#!/usr/bin/env ruby
# Pinned normalize_host and parse_uri (browser pageview normalizer), which rescue Addressable's InvalidURIError: compiled
# through mrbbc with a deterministic Addressable fixture (tests/mrbbc/discourse/host_fixture.rb). The CRuby references load
# the complete pinned snapshot. The native programs compile the extracted methods, with ActiveSupport's blank? replaced by
# fixture_blank? (each replacement must match exactly once). Rescue is the lowering's protected region.
require 'digest'
require 'json'
require 'open3'
require 'prism'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
fixtures = File.join(root, 'tests/mrbbc/discourse')
upstream = File.join(fixtures, 'upstream')
manifest = JSON.parse(File.read(File.join(upstream, 'manifest.json')))
raise 'Discourse fixture pin is stale' unless manifest.fetch('pin') == File.read(File.join(root, 'worlds/discourse/PIN')).strip
browser = File.join(upstream, 'browser_pageview_event_url_normalizer.rb')
raise 'browser normalizer changed' unless Digest::SHA256.file(browser).hexdigest == manifest.fetch('files').fetch(File.basename(browser))
host_fixture = File.join(fixtures, 'host_fixture.rb')

def definition(path, name)
  parsed = Prism.parse(File.read(path))
  raise "#{File.basename(path)} did not parse" unless parsed.success?
  queue = [parsed.value]
  until queue.empty?
    node = queue.shift
    return node.location.slice if node.is_a?(Prism::DefNode) && node.name == name
    queue.concat(node.compact_child_nodes)
  end
  raise "missing #{name}"
end

def adapt(body, replacements)
  replacements.reduce(body) do |text, (from, to)|
    raise "expected exactly one '#{from}'" unless text.scan(from).size == 1
    text.sub(from, to)
  end
end

active_support = <<~'RUBY_SOURCE'
  class String
    def blank?
      empty? || /\A[[:space:]]*\z/.match?(self)
    end
    def present?
      !blank?
    end
  end
  class NilClass
    def blank?
      true
    end
    def present?
      false
    end
  end
RUBY_SOURCE

native_helpers = <<~'RUBY_SOURCE'
  def fixture_blank?(value)
    value.nil? || value.empty? || /\A[[:space:]]*\z/.match?(value)
  end
RUBY_SOURCE

methods = adapt(definition(browser, :normalize_host), [['host.blank?', 'fixture_blank?(host)'], ['normalized.blank?', 'fixture_blank?(normalized)']]) +
          "\n" + adapt(definition(browser, :parse_uri), [['raw.blank?', 'fixture_blank?(raw)']])
native_class = "class BrowserPageviewEventUrlNormalizer\n#{methods}\nend\n"

entry = <<~'RUBY_SOURCE'
  name = ARGV[0]
  arg = ARGV[1] == "~" ? nil : ARGV[1]
  out = nil
  out = BrowserPageviewEventUrlNormalizer.normalize_host(arg) if name == "host"
  if name == "uri"
    uri = BrowserPageviewEventUrlNormalizer.send(:parse_uri, arg)
    out = uri.nil? ? nil : uri.scheme.to_s + "|" + uri.host.to_s
  end
  $stdout.write(out.nil? ? "<nil>" : out)
  0
RUBY_SOURCE

cases = [['host', '~'], ['host', ''], ['host', '  '], ['host', 'example.com'], ['host', 'WWW.Example.COM.'],
         ['host', 'www.example.com'], ['host', 'bad host'], ['host', 'x/y'], ['host', 'EXAMPLE.test'],
         ['host', 'a b'], ['host', 'invalid'],
         ['uri', '~'], ['uri', ''], ['uri', '  https://x.com/a?b=c  '], ['uri', 'invalid'], ['uri', 'bad input'],
         ['uri', 'https://example.com/p'], ['uri', 'example.com'], ['uri', 'ftp://h']]
checks = 0
Dir.mktmpdir('mrbbc-discourse-host') do |dir|
  expected = cases.map do |args|
    reference = File.join(dir, 'host-reference.rb')
    File.write(reference, "#{active_support}\nrequire #{host_fixture.dump}\nrequire #{browser.dump}\n#{entry}")
    out, err, status = Open3.capture3({ 'LANG' => 'C.UTF-8', 'LC_ALL' => 'C.UTF-8' }, RbConfig.ruby, reference, *args)
    raise "reference failed for #{args.inspect}: #{err}" unless status.success?
    out.b
  end
  program = File.join(dir, 'host-native.rb')
  File.write(program, "#{native_helpers}\n#{File.read(host_fixture)}\n#{native_class}#{entry}")
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [program], output: File.join(dir, "host-#{value}"), return_status: true, value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |args, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, *args)
        raise "#{args.inspect} layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless
          status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
  end
end
puts "Discourse normalize_host and parse_uri: #{cases.size} cases, #{checks} differential checks passed (3 layouts, default/stress GC)"
