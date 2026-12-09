#!/usr/bin/env ruby
# Pinned Discourse lib/image_sizer.rb, lib/slug.rb, lib/enum.rb (a Hash subclass), lib/notification_levels.rb and
# lib/trust_level.rb (tests/mrbbc/discourse/upstream, checked against manifest.json), compiled whole and unchanged through
# mrbbc. They depend on Rails: ActiveSupport's core extensions (blank?, present?, truncate,
# parameterize) come from active_support_prelude.rb, a stand-in written to ActiveSupport 8.1's definitions, and SiteSetting,
# I18n.with_locale, Emoji::EMOJI_CODE_REGEXP and CGI.escape from rails_fixtures.rb and cgi_fixture.rb. The CRuby reference loads
# the same files. Each case runs in three value layouts with default and stress GC and must match CRuby byte for byte.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_discourse_rails.rb [--activesupport]
#     --activesupport  also run the reference with the real activesupport and cgi gems in place of the stand-in and the CGI
#                      fixture (they must be installed; not used in CI), and require the same output: a check of the stand-in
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

names = %w[image_sizer.rb slug.rb enum.rb notification_levels.rb trust_level.rb]
files = names.map do |name|
  path = File.join(upstream, name)
  raise "#{name} snapshot changed" unless Digest::SHA256.file(path).hexdigest == manifest.fetch('files').fetch(name)
  if ENV['DISCOURSE_CHECKOUT']
    actual = File.join(ENV.fetch('DISCOURSE_CHECKOUT'), 'lib', name)
    raise "upstream differs: #{name}" unless File.binread(actual) == File.binread(path)
  end
  path
end
prelude = File.join(fixtures, 'active_support_prelude.rb')
cgi = File.join(fixtures, 'cgi_fixture.rb')
services = File.join(fixtures, 'rails_fixtures.rb')
entry = File.join(fixtures, 'rails_entry.rb')

long = 'word ' * 60
cases = [
  # ImageSizer: within both limits, either limit, both, the options over the settings, blank and String sizes, Floats
  ['image', 'resize', '690', '500', '100', '100'],
  ['image', 'resize', '690', '500', '690', '500'],
  ['image', 'resize', '690', '500', '1380', '500'],
  ['image', 'resize', '690', '500', '690', '1000'],
  ['image', 'resize', '690', '500', '3000', '2000'],
  ['image', 'resize', '690', '500', '3000', '2000', '300', '300'],
  ['image', 'resize', '690', '500', '3000', '2000', '-', '100'],
  ['image', 'resize', '690', '500', 's:1024', 's:768'],
  ['image', 'resize', '690', '500', 'f:1000.7', 'f:333.3'],
  ['image', 'resize', '690', '500', 'nil', '100'],
  ['image', 'resize', '690', '500', '100', 's:'],
  ['image', 'resize', '690', '500', 's:  ', '100'],
  ['image', 'resize', 's:800', 's:600', '1600', '1200'],
  ['image', 'resize', '690', '500', '7', '1'],
  ['image', 'crop', '690', '500', '100', '100'],
  ['image', 'crop', '690', '500', '3000', '2000'],
  ['image', 'crop', '690', '500', '1000', '100'],
  ['image', 'crop', '690', '500', '100', '3000'],
  ['image', 'crop', '690', '500', '3000', '2000', '200', '50'],
  ['image', 'crop', '690', '500', 's:', '100'],
  ['image', 'crop', '690', '500', 'f:690.9', 'f:12.5'],
  # Slug: the three methods by setting and by keyword, emoji codes, numbers only, separators, truncation, defaults
  ['slug', 'ascii', 'en', 'Hello World'],
  ['slug', 'ascii', 'en', "Don't Stop Me Now!"],
  ['slug', 'ascii', 'en', 'Café crème brûlée à la française'],
  ['slug', 'ascii', 'en', 'Ærøskøbing ŁÓDŹ İstanbul straße'],
  ['slug', 'ascii', 'en', 'Emoji :smile: and :+1: and :thumbsup:t2: stay out'],
  ['slug', 'ascii', 'en', '12345'],
  ['slug', 'ascii', 'en', '2026 年'],
  ['slug', 'ascii', 'en', '日本語のタイトル'],
  ['slug', 'ascii', 'en', '___--weird__--separators--___'],
  ['slug', 'ascii', 'en', '   '],
  ['slug', 'none', 'en', '-nil'],
  ['slug', 'none', 'en', '-nil', 'fallback'],
  ['slug', 'ascii', 'en', '42', 'post'],
  ['slug', 'ascii', 'en', long],
  ['slug', 'ascii', 'en', long, 'topic', '20'],
  ['slug', 'ascii', 'en', 'a-b-c-d-e-f-g', 'topic', '4'],
  ['slug', 'ascii', 'fr', 'Bonjour le monde'],
  ['slug', 'encoded', 'ja', '日本語のタイトル'],
  ['slug', 'encoded', 'en', 'Hello World: a/b?c#d[e]f@g!h$i&j\'k(l)m*n+o,p;q=r'],
  ['slug', 'encoded', 'en', '  Mixed CASE  with   spaces  '],
  ['slug', 'encoded', 'en', 'ünïcödé tëxt ~ % ` ^ | { } " < >'],
  ['slug', 'encoded', 'en', '1234'],
  ['slug', 'encoded', 'en', long],
  ['slug', 'none', 'zh_CN', '中文标题'],
  ['slug', 'none', 'en', 'Anything', 'topic-default'],
  ['slug', 'nil', 'en', 'Nil setting falls back to ascii'],
  ['slug', 'ascii', 'en', 'Keyword encoded', '-', '-', 'encoded'],
  ['slug', 'encoded', 'en', 'Keyword ascii', '-', '-', 'ascii'],
  ['slug', 'ascii', 'en', 'Keyword none', 'dflt', '-', 'none'],
  ['slug', 'ascii', 'en', 'Keyword nil', '-', '-', 'nil'],
  # the stand-in's own methods on their own
  ['prelude', 'plain text here', '', '  ', "\t\n", 'Ünïcode Wörds ok', 'a b', 'x' * 9, 'long words go here', '%~*+'],
  # Enum (a Hash subclass) built every way, NotificationLevels and TrustLevel over it
  ['enum']
]

def reference(dir, name, requires, entry)
  path = File.join(dir, name)
  File.write(path, "#{requires.join("\n")}\n#{File.read(entry)}")
  path
end

def run_ref(ref, args, unbundled: false)
  env = { 'LANG' => 'C.UTF-8' }
  # the real gems are outside the bundle: their reference runs without bundler's environment and gem paths
  %w[GEM_HOME GEM_PATH RUBYOPT RUBYLIB BUNDLE_GEMFILE BUNDLE_PATH BUNDLER_VERSION BUNDLER_SETUP].each { |k| env[k] = nil } if unbundled
  out, err, status = Open3.capture3(env, RbConfig.ruby, ref, *args)
  raise "reference failed for #{args.inspect}: #{err}" unless status.success? && err.empty?
  out.b
end

checks = 0
Dir.mktmpdir('mrbbc-discourse-rails') do |dir|
  sources = [prelude, cgi, services, *files]
  ref = reference(dir, 'reference.rb', sources.map { |p| "require #{p.inspect}" }, entry)
  expected = cases.map { |args| run_ref(ref, args) }

  if ARGV.include?('--activesupport')
    real = ['require "active_support"', 'require "active_support/core_ext/object/blank"',
            'require "active_support/core_ext/string/filters"', 'require "active_support/core_ext/string/inflections"',
            'require "active_support/core_ext/array/extract_options"', 'require "cgi"',
            *[services, *files].map { |p| "require #{p.inspect}" }]
    real_ref = reference(dir, 'real.rb', real, entry)
    cases.each_with_index do |args, index|
      got = run_ref(real_ref, args, unbundled: true)
      raise "stand-in differs from ActiveSupport for #{args.inspect}:\n#{expected[index]}real:\n#{got}" unless got == expected[index]
      checks += 1
    end
  end

  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [*sources, entry], output: File.join(dir, "rails-#{value}"), value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |args, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, *args)
        raise "rails #{args.inspect} layout=#{value} GC=#{threshold.inspect}:\n#{out.b.inspect} #{err}\nwant:\n#{expected[index].inspect}" unless
          status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
  end
end
real = ARGV.include?('--activesupport') ? ', checked against the real ActiveSupport' : ''
puts "Discourse ImageSizer, Slug, Enum, NotificationLevels and TrustLevel with the ActiveSupport stand-in: #{cases.size} " \
     "cases, #{checks} checks passed (#{names.size} whole files, 3 layouts, default/stress GC#{real})"
