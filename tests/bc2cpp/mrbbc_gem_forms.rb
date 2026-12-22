#!/usr/bin/env ruby
# Ruby forms the Discourse boot's gems use and the fork's mrbc lacks, compiled by mrbc_rb --mruby41 (bc2cpp's mrbbc route) and
# run by the mrbbc runtime: each tests/mrbbc/gem_forms program's `result` is printed with p and compared with its CRuby .want,
# with default and stress GC. (They are not in tests/mrbbc/lower, which compiles in mrbc's own language.)
#
#   bundle exec ruby tests/bc2cpp/mrbbc_gem_forms.rb
require 'open3'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
programs = Dir[File.join(root, 'tests/mrbbc/gem_forms/*.rb')].sort
abort 'no programs' if programs.empty?

checks = 0
Dir.mktmpdir('mrbbc-gem-forms') do |dir|
  programs.each do |program|
    name = File.basename(program, '.rb')
    lines = File.readlines(program)
    raise "#{name}: the last line must be `result`" unless lines.last == "result\n"

    source = File.join(dir, "#{name}.rb")
    File.write(source, lines[0..-2].join + "p(result)\n")
    exe = ScriptWorldMrbbcBuild.build(sources: [source], output: File.join(dir, name), value: '8')
    want = File.binread(program.sub(/\.rb\z/, '.want'))
    [nil, '1'].each do |threshold|
      out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
      raise "#{name} GC=#{threshold.inspect}:\n#{out}#{err}\nwant:\n#{want}" unless status.success? && err.empty? && out.b == want

      checks += 1
    end
  end
end
puts "mrbbc gem forms: #{programs.size} programs, #{checks} checks passed (default/stress GC)"
