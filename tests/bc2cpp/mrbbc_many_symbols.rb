#!/usr/bin/env ruby
# frozen_string_literal: true

# A program with more than 65,535 names (the closed world of a large application): its symbols still print, compare equal
# to the same names made at run time, and are found by computed sends and constants. The reference is CRuby.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_many_symbols.rb
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

NAMES = 70_000
program = +''
(0...NAMES).each_slice(1000).with_index { |s, i| program << "def group#{i} = [#{s.map { |k| ":s#{k}" }.join(', ')}]\n" }
program << <<~RUBY
  LIMIT = 7
  class Foo
    def s69998 = 42
    def s3 = LIMIT
  end
  all = []
  #{(0...(NAMES / 1000)).map { |i| "all.concat(group#{i})" }.join("\n")}
  p all.size, all.uniq.size, all[0], all[65_535], all[69_999].to_s
  p "s69999".to_sym == all[69_999], "s0".to_sym == all[0], "not_in_the_program".to_sym.to_s
  p Foo.new.send(all[69_998]), Foo.new.send("s3".to_sym), Foo.new.respond_to?(all[69_998]), Foo.new.respond_to?(all[1])
RUBY

Dir.mktmpdir('mrbbc-many-symbols') do |dir|
  source = File.join(dir, 'program.rb')
  File.write(source, program)
  want, = Open3.capture2(RbConfig.ruby, source)
  exe = File.join(dir, 'program')
  ScriptWorldMrbbcBuild.build(sources: [source], output: exe)
  out, err, st = Open3.capture3(exe)
  raise "the program failed (#{st}): #{err}" unless st.success?
  raise "differs from CRuby:\n#{out}\nwanted:\n#{want}" unless out == want
end
puts "mrbbc: a program of #{NAMES} names matches CRuby"
