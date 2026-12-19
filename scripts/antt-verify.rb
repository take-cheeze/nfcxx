#!/usr/bin/env ruby
# frozen_string_literal: true
# From a C++ source with contracts to a verdict (docs/notes/antt-contracts.md, "One command"): the magic comments are read, the unit is
# lowered to the Path B IR with the contracts carried in it, the IR of each contracted function becomes a term and a statement in AnTT
# (scripts/antt-ir.rb), and the proofs that the source names are checked against them, and rechecked by the slow kernel.
#
#   //@ proof ClampProof.antt          a proof module, a path relative to the source (any number of lines)
#   ruby scripts/antt-verify.rb [--fuel=N] [--allow-unproved] [--proof=FILE]... SRC.cpp
#
# Every contract of the source must be bound to a function that the IR subset of antt/src/Ir.antt holds, and must have a theorem
# `pub NAME_proved : NAME_spec` in one of the proof modules; otherwise the verdict is "refused", naming the contract
# (--allow-unproved: unproved contracts are listed, not refused: the statements are still generated and typed).
# Needs build/antt (scripts/setup-antt.sh) and build/pathb (scripts/setup-pathb.sh), or PATHB_CPFE.
# Exit status: 0 verified, 1 refused, 2 called wrongly, 3 a tool is not built.
Encoding.default_external = Encoding::UTF_8
Encoding.default_internal = nil
require "fileutils"
require "open3"
require "tmpdir"

ROOT = File.expand_path("..", __dir__)
fuel = nil
allow_unproved = false
proofs = []
src = nil
ARGV.each do |a|
  case a
  when /\A--fuel=(\d+)\z/ then fuel = $1
  when "--allow-unproved" then allow_unproved = true
  when /\A--proof=(.+)\z/ then proofs << File.expand_path($1)
  when /\A--/ then abort "antt-verify: unknown option #{a}"
  else src = a
  end
end
if src.nil? || !File.file?(src)
  warn "usage: antt-verify.rb [--fuel=N] [--allow-unproved] [--proof=FILE]... SRC"
  exit 2
end
src = File.expand_path(src)
{ "antt" => File.join(ROOT, "build/antt/bin/antt"),
  "pathb" => ENV["PATHB_CPFE"] || File.join(ROOT, "build/pathb/cmake/bin/cpfe") }.each do |what, path|
  next if File.executable?(path)
  warn "antt-verify: #{what} is not built (#{path}): scripts/setup-#{what}.sh"
  exit 3
end

# the proofs the source names, beside it
File.read(src, encoding: "UTF-8").scan(%r{^\s*(?://|#|--)@\s+proof\s+(\S+)}) { proofs << File.expand_path($1, File.dirname(src)) }
proofs.uniq!
proofs.each { |p| (warn "antt-verify: no proof module #{p}"; exit 1) unless File.file?(p) }

def run!(*cmd, env: {}, chdir: ROOT)
  out, st = Open3.capture2e(env, *cmd, chdir: chdir)
  [out, st]
end

Dir.mktmpdir("antt-verify") do |tmp|
  contracts = File.join(tmp, "contracts")
  out, st = run!("ruby", File.join(ROOT, "scripts/antt-contracts.rb"), "--ir=#{contracts}", src)
  (warn out; exit 1) unless st.success?
  names = File.readlines(contracts, encoding: "UTF-8").map { |l| l[/\(name "([^"]+)"\)/, 1] }.compact
  if names.empty?
    warn "antt-verify: #{src} has no contract (`//@ fn NAME ...`)"
    exit 1
  end
  ir = File.join(tmp, "unit.ir")
  # the IR is the standard output; the front end's warnings (an unused variable, ...) are on standard error and not part of it
  out, err, st = Open3.capture3({ "NFCXX_IR_CONTRACTS" => contracts }, "ruby", File.join(ROOT, "scripts/pathb-dump.rb"), "--ir", src, chdir: ROOT)
  (warn err.lines.last(5).join; warn "antt-verify: lowering #{src} failed"; exit 1) unless st.success?
  File.write(ir, out, encoding: "UTF-8")
  unbound = out.lines.grep(/\A\(unsupported contract /)
  unless unbound.empty?
    warn unbound.join.gsub("(unsupported contract ", "antt-verify: contract ").gsub(/\)\s*$/, "")
    warn "antt-verify: refused: a contract is bound to no function"
    exit 1
  end

  # the theorems that the proof modules hold: `pub NAME_proved : NAME_spec`
  proved = {}
  proofs.each do |p|
    mod = File.basename(p, ".antt")
    File.read(p, encoding: "UTF-8").scan(/^\s*pub\s+(\w+)_proved\s*:\s*\1_spec\b/) { proved[$1] = "nfcxx.#{mod}.#{$1}_proved" }
  end
  missing = names.reject { |n| proved.key?(n) }
  unless missing.empty? || allow_unproved
    missing.each { |n| warn "antt-verify: contract #{n}: no proof (`pub #{n}_proved : #{n}_spec` in a module named by `//@ proof`)" }
    warn "antt-verify: refused: #{missing.size} contract(s) without a proof (--allow-unproved to type the statements alone)"
    exit 1
  end

  cmd = ["ruby", File.join(ROOT, "scripts/antt-ir.rb"), "--check"]
  cmd << "--fuel=#{fuel}" if fuel
  cmd << "--recheck=#{names.select { |n| proved.key?(n) }.map { |n| proved[n] }.join(",")}" unless proved.empty?
  proofs.each { |p| cmd << "--proof=#{p}" }
  cmd << ir
  out, st = run!(*cmd)
  unless st.success?
    warn out.lines.reject { |l| l.include?("warning:") || l =~ /admitted, 0 rejected, 0 with holes/ }.join
    warn "antt-verify: refused"
    exit 1
  end
  out.lines.grep(/rechecked/).each { |l| puts l.sub("antt-ir: antt-core rechecked nfcxx.", "  slow kernel: ") }
  names.each { |n| puts "antt-verify: #{n}: #{proved.key?(n) ? "proved" : "statement typed, not proved"}" }
  puts "antt-verify: #{src}: #{missing.empty? ? "verified" : "typed (#{missing.size} unproved)"}: #{names.size} contract(s), fuel #{fuel || 100}"
end
