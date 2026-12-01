#!/usr/bin/env ruby
# Pinned normalize_site_path (browser pageview normalizer) and Email.site_title, compiled through mrbbc.
# The CRuby references load the complete pinned snapshots. The native programs compile the extracted method bodies.
# ActiveSupport's present?, blank? and presence are replaced by named fixture helpers in the native body. Each
# replacement must match exactly once. parse_uri and SiteSetting are explicit boundary fixtures.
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
email = File.join(upstream, 'email.rb')
[browser, email].each do |snapshot|
  raise "snapshot changed: #{snapshot}" unless Digest::SHA256.file(snapshot).hexdigest == manifest.fetch('files').fetch(File.basename(snapshot))
end
if ENV['DISCOURSE_CHECKOUT']
  raise 'upstream browser normalizer differs' unless File.binread(File.join(ENV.fetch('DISCOURSE_CHECKOUT'), 'lib/browser_pageview_event_url_normalizer.rb')) == File.binread(browser)
  raise 'upstream email differs' unless File.binread(File.join(ENV.fetch('DISCOURSE_CHECKOUT'), 'lib/email.rb')) == File.binread(email)
end

def definition(path, name)
  parsed = Prism.parse(File.read(path))
  raise "#{File.basename(path)} did not parse" unless parsed.success?
  queue = [parsed.value]
  until queue.empty?
    node = queue.shift
    return node.location.slice if node.is_a?(Prism::DefNode) && node.name == name
    queue.concat(node.compact_child_nodes)
  end
  raise "missing #{name} in #{File.basename(path)}"
end

# Replace one ActiveSupport call with a named fixture helper; the pattern must occur exactly once.
def adapt(body, replacements)
  replacements.reduce(body) do |text, (from, to)|
    raise "expected exactly one '#{from}'" unless text.scan(from).size == 1
    text.sub(from, to)
  end
end

# CRuby stand-ins for ActiveSupport, used only by the references (the oracle keeps the unchanged snapshot bodies).
active_support = <<~'RUBY_SOURCE'
  class String
    def blank?
      empty? || /\A[[:space:]]*\z/.match?(self)
    end
    def present?
      !blank?
    end
    def presence
      present? ? self : nil
    end
  end
  class NilClass
    def blank?
      true
    end
    def present?
      false
    end
    def presence
      nil
    end
  end
RUBY_SOURCE

# normalize_site_path -----------------------------------------------------------
site_path_native_helpers = <<~'RUBY_SOURCE'
  def fixture_blank?(value)
    value.nil? || value.empty? || /\A[[:space:]]*\z/.match?(value)
  end
  def fixture_present?(value)
    !fixture_blank?(value)
  end
RUBY_SOURCE
site_path_boundaries = <<~'RUBY_SOURCE'
  class FixtureSiteUri
    def initialize(scheme, host, path, query)
      @scheme = scheme
      @host = host
      @path = path
      @query = query
    end
    def scheme
      @scheme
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
  # The token is "nil" for an unparseable input, else "scheme|host|path|query" with "~" for an absent field.
  class BrowserPageviewEventUrlNormalizer
    def self.parse_uri(raw)
      return nil if raw == "nil"
      scheme, host, path, query = raw.split("|", -1).map { |field| field == "~" ? nil : field }
      FixtureSiteUri.new(scheme, host, path, query)
    end
  end
RUBY_SOURCE
site_path_entry = <<~'RUBY_SOURCE'
  value = BrowserPageviewEventUrlNormalizer.normalize_site_path(ARGV[0])
  $stdout.write(value.nil? ? "<nil>" : value)
  0
RUBY_SOURCE
site_path_body = adapt(definition(browser, :normalize_site_path), [
  ['uri.scheme.present?', 'fixture_present?(uri.scheme)'],
  ['uri.host.blank?', 'fixture_blank?(uri.host)'],
  ['path.blank?', 'fixture_blank?(path)']
])
site_path_native = "class BrowserPageviewEventUrlNormalizer\n  MAX_LENGTH = 2000\n" \
                   "#{definition(browser, :normalized_path)}\n#{site_path_body}\nend\n" \
                   "MAX_LENGTH = BrowserPageviewEventUrlNormalizer::MAX_LENGTH\n"

site_path_cases = [
  'nil',
  'https|example.com|/|~', 'https|example.com|~|~', 'https|example.com|/topics///|utm_source=x&id=1',
  'https|example.com|///|~', 'https|example.com|/path/|~', 'http|example.com|/a|q=1',
  'ftp|example.com|/a|~', 'https|~|/a|~', 'https|  |/a|~', 'https||/a|~',
  '~|~|/a|~', '~|example.com|/a|~', '~|~|relative///|~', '~|~|~|~', '~|~||~', '|||', '||/a|',
  'https|example.com|/日本語///|~', 'https|example.com|/encoded%2F///|~',
  'https|example.com|/' + 'a' * 1990 + '|~', 'https|example.com|/' + 'a' * 1998 + '|~',
  'https|example.com|/' + 'a' * 1999 + '日|~', 'https|example.com|/' + '日' * 700 + '|~',
  'https|example.com|/' + '😀' * 510 + '|~'
]

# Email.site_title ---------------------------------------------------------------
site_title_boundaries = <<~'RUBY_SOURCE'
  class SiteSetting
    def self.configure(email_site_title, title)
      @email_site_title = email_site_title
      @title = title
    end
    def self.email_site_title
      @email_site_title
    end
    def self.title
      @title
    end
  end
RUBY_SOURCE
site_title_native_helpers = <<~'RUBY_SOURCE'
  def fixture_blank?(value)
    value.nil? || value.empty? || /\A[[:space:]]*\z/.match?(value)
  end
  def fixture_presence(value)
    fixture_blank?(value) ? nil : value
  end
RUBY_SOURCE
site_title_entry = <<~'RUBY_SOURCE'
  email_title = ARGV[0] == "~" ? nil : ARGV[0]
  title = ARGV[1] == "~" ? nil : ARGV[1]
  SiteSetting.configure(email_title, title)
  value = Email.site_title
  $stdout.write(value.nil? ? "<nil>" : value)
  0
RUBY_SOURCE
site_title_body = adapt(definition(email, :site_title), [
  ['SiteSetting.email_site_title.presence', 'fixture_presence(SiteSetting.email_site_title)']
])
site_title_native = "module Email\n#{site_title_body}\nend\n"
site_title_cases = [
  ['~', '~'], ['', 'Forum'], ['  ', 'Forum'], ['Mail Title', 'Forum'], ['Mail Title', '~'], ['~', '~'],
  ['日本語', 'Forum'], ['', ''], ['	 ', '~']
]

checks = 0
Dir.mktmpdir('mrbbc-discourse-site') do |dir|
  # Empty stand-in for the email snapshot's unused `mail` require; no MIME parsing is performed.
  mail_dir = File.join(dir, 'stub')
  Dir.mkdir(mail_dir)
  File.write(File.join(mail_dir, 'mail.rb'), '')

  site_path_expected = site_path_cases.map do |arg|
    reference = File.join(dir, 'site-path-reference.rb')
    File.write(reference, "#{active_support}\nrequire #{browser.dump}\n#{site_path_boundaries}\n#{site_path_entry}")
    # Pin UTF-8: ARGV strings take the locale's encoding, and scrub would replace every byte under US-ASCII.
    out, err, status = Open3.capture3({ 'LANG' => 'C.UTF-8', 'LC_ALL' => 'C.UTF-8' }, RbConfig.ruby, reference, arg)
    raise "normalize_site_path reference failed for #{arg.inspect}: #{err}" unless status.success? && err.empty?
    out.b
  end
  site_path_program = File.join(dir, 'site-path-native.rb')
  File.write(site_path_program, "#{site_path_native_helpers}\n#{site_path_native}#{site_path_boundaries}\n#{site_path_entry}")
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [site_path_program], output: File.join(dir, "site-path-#{value}"),
                                      return_status: true, value: value)
    [nil, '1'].each do |threshold|
      site_path_cases.each_with_index do |arg, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, arg)
        raise "normalize_site_path #{arg.inspect} layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless
          status.success? && err.empty? && out.b == site_path_expected[index]
        checks += 1
      end
    end
  end

  site_title_expected = site_title_cases.map do |args|
    reference = File.join(dir, 'site-title-reference.rb')
    File.write(reference, "#{active_support}\n#{site_title_boundaries}\nrequire #{email.dump}\n#{site_title_entry}")
    out, err, status = Open3.capture3({ 'RUBYLIB' => mail_dir, 'LANG' => 'C.UTF-8', 'LC_ALL' => 'C.UTF-8' }, RbConfig.ruby, reference, *args)
    raise "site_title reference failed for #{args.inspect}: #{err}" unless status.success? && err.empty?
    out.b
  end
  site_title_program = File.join(dir, 'site-title-native.rb')
  File.write(site_title_program, "#{site_title_native_helpers}\n#{site_title_boundaries}\n#{site_title_native}#{site_title_entry}")
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [site_title_program], output: File.join(dir, "site-title-#{value}"),
                                      return_status: true, value: value)
    [nil, '1'].each do |threshold|
      site_title_cases.each_with_index do |args, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, *args)
        raise "site_title #{args.inspect} layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless
          status.success? && err.empty? && out.b == site_title_expected[index]
        checks += 1
      end
    end
  end
end
puts "Discourse normalize_site_path: #{site_path_cases.size} cases; Email.site_title: #{site_title_cases.size} cases; " \
     "#{checks} differential checks passed (3 layouts, default/stress GC)"
