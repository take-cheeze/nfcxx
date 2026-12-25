#!/usr/bin/env ruby
# frozen_string_literal: true

# Zeitwerk makes a module for a directory without a file of its own, so no file of a closed program opens it:
# scripts/discourse-world-sources.rb --namespaces writes it. tests/mrbbc/implicit_namespaces, compiled with those sources, prints what it
# prints in CRuby, where a const_missing (as Zeitwerk's autoloads) loads each file or makes the module.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_implicit_namespaces.rb
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'
require_relative '../../scripts/discourse-world-sources'

dir = File.join(File.expand_path('../..', __dir__), 'tests/mrbbc/implicit_namespaces')
main = File.join(dir, 'main.rb')
autoloads = <<~RUBY
  class Module
    def const_missing(name)
      path = [*(to_s.split("::") unless equal?(Object)), name].join("/").gsub(/([a-z])([A-Z])/, '\\\\1_\\\\2').downcase
      full = File.join(#{File.join(dir, 'lib').dump}, path)
      if File.file?(full + ".rb") then load(full + ".rb")
      elsif File.directory?(full) then const_set(name, Module.new)
      else return super
      end
      const_get(name)
    end
  end
  load #{main.dump}
RUBY
expected, err, st = Open3.capture3(RbConfig.ruby, '-e', autoloads)
raise "reference: #{err}" unless st.success?

files = %w[second_factor/auth_manager.rb second_factor/actions/base.rb workflows/policy/can_manage.rb named.rb named/part.rb]
        .map { |file| File.join(dir, 'lib', file) } << main
checks = 0
Dir.mktmpdir('mrbbc-namespaces') do |tmp|
  names = DiscourseWorldSources.implicit_namespaces(files)
  raise "namespaces: #{names}" unless names == { 'SecondFactor' => 0, 'Workflows' => 2, 'Workflows::Policy' => 2 }

  own = File.join(tmp, 'second_factor.rb')
  File.write(own, "module SecondFactor; end\n")
  names = DiscourseWorldSources.implicit_namespaces([own, *files])
  raise "a module with a file of its own: #{names}" unless names == { 'Workflows' => 3, 'Workflows::Policy' => 3 }

  world = DiscourseWorldSources.with_namespaces(files, tmp)
  checks += 1
  %w[8 4].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [DiscourseWorldSources::PRELUDE, *world], output: File.join(tmp, "namespaces-#{value}"), value: value)
    out, err, st = Open3.capture3(exe)
    raise "layout=#{value}:\n#{out}#{err}\nwant:\n#{expected}" unless st.success? && err.empty? && out == expected

    checks += 1
  end
end
puts "implicit namespaces: #{checks} checks passed"
