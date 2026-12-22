#!/usr/bin/env ruby
# frozen_string_literal: true

# The closed-world SOURCE LIST of the Discourse production boot: the app, its plugins and every Gemfile dependency the boot loads.
#
#   ruby scripts/discourse-world-sources.rb [--manifest FILE] [-o sources.txt]
#
# Reads the manifest scripts/discourse-discover.sh writes (default build/discourse-discovery/manifest.json) and prints the Ruby
# files of its loaded features in load order, one absolute path a line, after the closed-world prelude. The exclusions are
# scripts/mrbbc-gem-sources.rb's (native extensions, the files the runtime provides, rubygems and bundler). Run it with the Ruby
# that booted: $RUBY paths resolve against this interpreter's library. A file the manifest names that is not on disk is an error.
require 'json'
require 'optparse'
require 'rbconfig'
require_relative 'mrbbc-gem-sources'

module DiscourseWorldSources
  ROOT = File.expand_path('..', __dir__)
  MANIFEST = File.join(ROOT, 'build/discourse-discovery/manifest.json')
  PRELUDE = File.join(ROOT, 'tests/mrbbc/runtime/closed_world_prelude.rb')

  # [files, dropped {reason => count}]
  def self.list(manifest = MANIFEST)
    data = JSON.parse(File.read(manifest, encoding: Encoding::UTF_8))
    booted = data.fetch('ruby').fetch('version')
    abort "the boot ran Ruby #{booted}, this is #{RUBY_VERSION}: run with the Ruby that booted" unless booted == RUBY_VERSION

    base = File.dirname(manifest)
    gemroot = File.join(base, "gems/ruby/#{RbConfig::CONFIG['ruby_version']}")
    config = RbConfig::CONFIG
    stdlib = %w[rubylibdir rubyarchdir sitelibdir vendorlibdir].map { |k| config[k] }
    files = [PRELUDE]
    dropped = Hash.new(0)
    data.fetch('loaded_features').each do |feature|
      path = feature.fetch('path')
      if feature['kind'] != 'ruby'
        dropped['native extension'] += 1
        next
      end
      full = path.sub('$WORLD', data.fetch('root')).sub('$RUBY/rubylibdir', config['rubylibdir'])
      if path.start_with?('$GEM/')
        rel = path.delete_prefix('$GEM/')
        candidates = ["#{gemroot}/gems/#{rel}", "#{gemroot}/bundler/gems/#{rel}",
                      "#{config['prefix']}/lib/ruby/gems/#{config['ruby_version']}/gems/#{rel}"]
        full = candidates.find { |c| File.file?(c) } || candidates.first
      end
      if (reason = MrbbcGemSources.excluded(full, stdlib))
        dropped[reason[/\A[^:]+/]] += 1
      elsif File.file?(full)
        files << full
      else
        abort "#{manifest}: no file for #{path} (#{full})"
      end
    end
    [files, dropped]
  end
end

if $PROGRAM_NAME == __FILE__
  manifest = DiscourseWorldSources::MANIFEST
  out = nil
  OptionParser.new do |o|
    o.on('--manifest FILE') { |v| manifest = File.expand_path(v) }
    o.on('-o FILE') { |v| out = v }
  end.parse!
  files, dropped = DiscourseWorldSources.list(manifest)
  text = files.join("\n") + "\n"
  out ? File.write(out, text) : print(text)
  warn "discourse-world-sources: #{files.size} files; left out #{dropped.map { |k, v| "#{k} #{v}" }.join(', ')}"
end
