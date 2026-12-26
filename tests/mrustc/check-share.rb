#!/usr/bin/env ruby
# frozen_string_literal: true
# The translator's functions lowered in several processes (MonomirParallel.lower): the lines and the array types are those of one
# process, in its order, whatever the sizes of the functions, also where a child fails; and MonomirFunctionCache's keys tell the
# states that this goes through apart.
require "tmpdir"
Dir.chdir(File.expand_path("../..", __dir__))
require "./scripts/monomir-parallel"
require "./scripts/monomir-function-cache"

PARENT = Process.pid
lines = nil
fails = false
# (a function is a list of words: `lit N` names a literal and `arr N` an array type, both written where they are first used)
lower_one = lambda do |fn|
  fn[:body].scan(/(lit|arr) (\d+)/) do |kind, n|
    if kind == "arr" then $array_types["[u8; #{n}]"] = true
    elsif !$literal_names[n]
      $literal_names[n] = "strlit_#{n}"
      lines << "(data \"strlit_#{n}\" (string \"#{n}\"))"
    end
  end
  raise "a child fails" if fails && Process.pid != PARENT && fn[:body].include?("fail")

  lines << "(function \"#{fn[:header]}\" #{fn[:body]})"
end
run = lambda do |functions, jobs|
  lines = ["(ir-module)"]
  $array_types = { "[u8; 0]" => true }
  $literal_names = {}
  apart = jobs > 1 && MonomirParallel.lower(functions, functions.each_index.to_a, jobs, lower_one, lines, nil, nil)
  functions.each { |fn| lower_one.call(fn) } unless apart
  [apart, lines, $array_types.keys]
end

random = Random.new(1)
apart = failed = 0
$stderr.reopen(File::NULL)   # (what a child that fails says)
150.times do |n|
  functions = Array.new(random.rand(1..9)) do |i|
    words = Array.new(random.rand(0..6)) { "#{%w[lit arr].sample(random: random)} #{random.rand(8)}" }
    { header: "f#{i}", body: (words + ["x" * [0, 10, 3000].sample(random: random)] + (random.rand(6).zero? ? ["fail"] : [])).join(" ") }
  end
  want = run.call(functions, 1)
  [false, true].each do |failing|
    fails = failing
    got = run.call(functions, 4)
    apart += 1 if got[0]
    failed += 1 if got[0] && failing && functions.any? { |fn| fn[:body].include?("fail") }
    abort "case #{n}: #{got.inspect}\nnot #{want.inspect}" unless got[1..] == want[1..]
  end
end
abort "#{apart} shared out, #{failed} with a child that may fail" unless apart > 150 && failed > 40
puts "ok   #{apart} modules lowered in shares, #{failed} with a child that may fail"

# one function that is nearly all: two processes at most, and none for one function alone
forks = 0
MonomirParallel.define_singleton_method(:fork) { |&block| forks += 1; Process.fork(&block) }
fails = false
run.call([{ header: "large", body: "x" * 60_000 }, *Array.new(5) { |i| { header: "f#{i}", body: "x" * 4000 } }], 4)
abort "#{forks} children" unless forks == 1
run.call([{ header: "large", body: "x" * 60_000 }], 4)
abort "#{forks} children" unless forks == 1
puts "ok   no more shares than the largest function allows"

Dir.mktmpdir do |dir|
  scope = Object.new
  def scope.digest(*) = "scope"
  cache = MonomirFunctionCache.new(dir, scope)
  fn = { header: "f", body: "x" }
  $unknown_intrinsics = nil
  $literal_names = {}
  $array_types = { "a" => true }
  cache.lookup(fn)
  cache.store("text")
  abort "an entry is not found" unless cache.lookup(fn) == "text"
  $array_types = { "b" => true }
  abort "a state of the same size has the same key" if cache.lookup(fn)
end
puts "ok   two states of one size have two keys"
