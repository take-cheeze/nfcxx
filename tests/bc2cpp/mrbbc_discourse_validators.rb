#!/usr/bin/env ruby
# Pinned Discourse lib/validators: 24 site-setting validators (tests/mrbbc/discourse/upstream/validators, checked against
# manifest.json), compiled whole and unchanged through mrbbc. They read SiteSetting, call I18n.t and
# CategoriesController::MIN_CATEGORIES_TOPICS (validators_fixtures.rb) and ActiveSupport's blank?/present?
# (active_support_prelude.rb). The CRuby reference loads the same files. Each group runs in three value layouts with
# default and stress GC and must match CRuby byte for byte.
#
# Left out: allowed_iframes_validator.rb and csp_script_src_validator.rb, whose blocks use Ruby 3.4's `it`, which the CRuby
# 3.3 reference reads as a method call; and the validators that query models (Category, UserNameSuggester), Mail or files.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_discourse_validators.rb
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

names = manifest.fetch('files').keys.grep(%r{\Avalidators/}).sort
raise "expected 24 validators, the manifest has #{names.size}" unless names.size == 24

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
groups = %w[lists regex numbers logins email locale misc]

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
