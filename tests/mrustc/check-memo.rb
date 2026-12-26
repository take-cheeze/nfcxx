#!/usr/bin/env ruby
# encoding: utf-8
# The incremental scan of scripts/monomir-memo.rb gives String#scan's result: random texts of the dump's tokens, a
# random edit between each pair, and the translator's patterns (with one that matches the empty string, which is
# scanned plainly). Run: ruby tests/mrustc/check-memo.rb [seed]
require "tmpdir"
require_relative "../../scripts/monomir-memo"
MonomirMemo.enable
srand((ARGV[0] || 7).to_i)
words = ["fn", "type", "static", "let", "var1", "var22", "{", "}", ";", "(", ")", "=", "Zabc", "Zde[", "Z9.", "1", "\"s\"", "é", "ß", "/*", "*/", ":", "&x", "\n", "\n", "\t", " ", " "]
res = [/^fn ([^\n]+?)\s*\{\n(.*?)\n\}/m, /(?<![A-Za-z0-9_$])(Z[A-Za-z0-9_$]+)\s*(?:\.\s*\d|\[)/, /^fn .+$/, /^type (.+?) \{\n(.*?)\n\}/m,
       /^\tlet \S+: (&[^\n;]+);$/, /var\d+/, /x*/, /^static (.+?): (.+?) = (.*?);\n/m, /\/\* (.+?) \*\/\nfn (\S+?)\(/]
res += [/^fn ([^\n]+?) = ([^\n]*?);\n/, /^let .+$/]
breakers = { res[1] => ";", res[2] => "\n", res[4] => "\n", res[-2] => "\n", res[-1] => "\n" }
gen = ->(n) { Array.new(n) { words.sample }.join }
src = gen.call(4000)
bad = 0
400.times do |i|
  MonomirMemo.learn(src) { res.each { |re| MonomirMemo.scan(src, re, breakers[re]) } }
  a = rand(src.size); l = rand(60); ins = gen.call(rand(40))
  nsrc = (src[0, a].to_s + ins + src[a + l..].to_s)
  nsrc = gen.call(rand(30)) + nsrc if i % 37 == 0
  nsrc += gen.call(rand(30)) if i % 41 == 0
  nsrc = src.dup if i % 53 == 0
  MonomirMemo.begin(nsrc)
  res.each { |re| bad += 1 unless MonomirMemo.scan(nsrc, re, breakers[re]) == nsrc.scan(re) }
  src = nsrc
end
# What a build kept is the next one's, by way of the file that it leaves: a value that it asked for, whether it was known or made.
used = File.join(Dir.mktmpdir, "used")
at_exit { FileUtils.rm_rf(File.dirname(used)) }
keep = ->(key) { made = false; [MonomirMemo.keep(:upper, key) { made = true; key.upcase }, made] }
build = lambda do |*keys|
  MonomirMemo.begin(src)
  keys.map(&keep).tap { MonomirMemo.save_used(used) }
end
abort "check-memo: keep" unless build.call("a", "b") == [["A", true], ["B", true]]
MonomirMemo.learn(src, MonomirMemo.take_used(used)) { nil }
abort "check-memo: a value was not kept" unless build.call("a", "c") == [["A", false], ["C", true]]
MonomirMemo.learn(src, MonomirMemo.take_used(used)) { nil }
abort "check-memo: other values than the last build's" unless build.call("a", "b", "c") == [["A", false], ["B", true], ["C", false]]
File.unlink(used)
abort "check-memo: no file" unless MonomirMemo.take_used(used).nil?
MonomirMemo.learn(src, nil) { nil }
abort "check-memo: the state before was dropped" unless build.call("c") == [["C", false]]
MonomirMemo.learn(src, { upper: { "é" => "É" } }) { res.each { |re| MonomirMemo.scan(src, re, breakers[re]) } }
state = File.join(File.dirname(used), "state")
MonomirMemo.save_file(state)
MonomirMemo.disable
MonomirMemo.enable
MonomirMemo.load_file(state)
MonomirMemo.begin(src)
res.each { |re| bad += 1 unless MonomirMemo.scan(src, re, breakers[re]) == src.scan(re) }
abort "check-memo: the file has another state" unless keep.call("é") == ["É", false]
abort "check-memo: #{bad} scans differ from String#scan" unless bad.zero?
puts "check-memo: ok"
