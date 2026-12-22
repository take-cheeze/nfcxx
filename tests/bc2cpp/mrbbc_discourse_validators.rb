#!/usr/bin/env ruby
# Pinned Discourse lib/validators: 30 site-setting validators (tests/mrbbc/discourse/upstream/validators, checked against
# manifest.json), compiled whole and unchanged through mrbbc. They read SiteSetting, call I18n.t, Category.exists?,
# UserNameSuggester.sanitize_username and CategoriesController::MIN_CATEGORIES_TOPICS (validators_fixtures.rb) and
# ActiveSupport's blank?/present?/presence (active_support_prelude.rb). The CRuby reference loads the same files. Each group
# runs in three value layouts with default and stress GC and must match CRuby byte for byte.
#
# The reference is the Ruby running this script, which must be 3.4 or newer: two validators' blocks use `it`.
# Left out: the validators that query models beyond Category.exists?, parse with Mail, or connect to servers (POP3).
#
#   bundle exec ruby tests/bc2cpp/mrbbc_discourse_validators.rb
require 'digest'
require 'json'
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

abort "the CRuby reference must be Ruby 3.4 or newer (`it`), not #{RUBY_VERSION}" if Gem::Version.new(RUBY_VERSION) < Gem::Version.new('3.4')

root = File.expand_path('../..', __dir__)
fixtures = File.join(root, 'tests/mrbbc/discourse')
upstream = File.join(fixtures, 'upstream')
manifest = JSON.parse(File.read(File.join(upstream, 'manifest.json')))
raise 'Discourse fixture pin is stale' unless manifest.fetch('pin') == File.read(File.join(root, 'worlds/discourse/PIN')).strip

# (email_address_validator.rb is compiled by mrbbc_discourse_rt.rb, with its Mail stand-in, and objects_setting_validator.rb by
# mrbbc_discourse_misc.rb, with its schema-validator and JSON stand-ins, and pop3_polling_enabled_setting_validator.rb by
# mrbbc_discourse_batch8.rb, and the validators of mrbbc_discourse_batch13.rb and batch14.rb there)
OTHER_TESTS = %w[validators/email_address_validator.rb validators/objects_setting_validator.rb
                 validators/pop3_polling_enabled_setting_validator.rb
                 validators/emoji_picker_pinned_groups_validator.rb validators/integer_setting_validator.rb
                 validators/stripped_length_validator.rb validators/censored_words_validator.rb
                 validators/unicode_username_allowlist_validator.rb validators/user_password_validator.rb].freeze
names = manifest.fetch('files').keys.grep(%r{\Avalidators/}).reject { |n| OTHER_TESTS.include?(n) }.sort
raise "expected 30 validators, the manifest has #{names.size}" unless names.size == 30

files = names.map do |name|
  path = File.join(upstream, name)
  raise "#{name} snapshot changed" unless Digest::SHA256.file(path).hexdigest == manifest.fetch('files').fetch(name)
  if ENV['DISCOURSE_CHECKOUT']
    actual = File.join(ENV.fetch('DISCOURSE_CHECKOUT'), 'lib', name)
    raise "upstream differs: #{name}" unless File.binread(actual) == File.binread(path)
  end
  path
end
sources = [File.join(fixtures, 'active_support_prelude.rb'), File.join(fixtures, 'validators_fixtures.rb'), *files]
entry = File.join(fixtures, 'validators_entry.rb')
groups = %w[lists regex numbers logins email locale misc more]

checks = 0
Dir.mktmpdir('mrbbc-discourse-validators') do |dir|
  ref = File.join(dir, 'reference.rb')
  File.write(ref, "#{sources.map { |p| "require #{p.inspect}" }.join("\n")}\n#{File.read(entry)}")
  expected = groups.map do |group|
    out, err, status = Open3.capture3({ 'LANG' => 'C.UTF-8' }, RbConfig.ruby, ref, group)
    raise "reference failed for #{group}: #{err}" unless status.success? && err.empty?
    raise "reference printed nothing for #{group}" if out.empty?

    out.b
  end

  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [*sources, entry], output: File.join(dir, "validators-#{value}"), value: value)
    [nil, '1'].each do |threshold|
      groups.each_with_index do |group, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, group)
        raise "validators #{group} layout=#{value} GC=#{threshold.inspect}:\n#{out.b}#{err}\nwant:\n#{expected[index]}" unless
          status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
  end
end
puts "Discourse site-setting validators: #{groups.size} groups, #{checks} checks passed " \
     "(#{names.size} whole files, 3 layouts, default/stress GC)"
