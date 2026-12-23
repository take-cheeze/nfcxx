#!/usr/bin/env ruby
# frozen_string_literal: true
#
# Makes 16-bit code (.code16gcc) of the i386 sources in DIR/*/, less the statements that qbe-as does not take there (which LINES, built
# from lines.cpp, says); every third file goes back to .code32 in the middle. tests/qbe-as/code16.rb DIR LINES
dir, tool = ARGV
files = Dir["#{dir}/*/*.s"]
stmts = files.flat_map { |f| File.readlines(f, chomp: true) }.grep(/\A\s+[a-z]/).uniq
r = IO.popen([tool, "i386", "\t.code16gcc\n"], "r+") { |p| w = Thread.new { p.puts stmts; p.close_write }; p.readlines.tap { w.join } }
bad = stmts.zip(r).filter_map { |s, x| s if x.to_i != 1 }.to_h { |s| [s, 1] }
files.each_with_index { |f, k| t = File.readlines(f, chomp: true).reject { |l| bad[l] }; t.insert(t.size / 2, "\t.code32") if k % 3 == 0; File.write(f, "\t.code16gcc\n" + t.join("\n") + "\n") }
