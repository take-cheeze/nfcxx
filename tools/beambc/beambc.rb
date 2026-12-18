#!/usr/bin/env ruby
# beambc: BEAM bytecode to Path B IR (docs/notes/beam-pathb.md). This file is the command line.
#   ruby tools/beambc/beambc.rb --dump FILE.beam     # the tables and the generic instructions of every function
#   ruby tools/beambc/beambc.rb --roundtrip FILE...  # decode, encode again, compare with the Code chunk (exit 1 on a difference)
require_relative "beam_file"

def operand_s(bf, o)
  case o[0]
  when :a then o[1].zero? ? "nil" : "'#{bf.atom_name(o[1])}'"
  when :list then "[" + o[1].map { |e| operand_s(bf, e) }.join(", ") + "]"
  when :alloc then "alloc(" + o[1].map { |k, n| "#{%w[words floats funs][k] || k}=#{n}" }.join(",") + ")"
  when :xt, :yt then "#{o[0] == :xt ? 'x' : 'y'}#{o[1]}:t#{o[2]}"
  when :x, :y then "#{o[0]}#{o[1]}"
  when :f then "f#{o[1]}"
  when :lit then "lit#{o[1]}"
  when :fr then "fr#{o[1]}"
  when :i then "#{o[1]}"
  when :u then "##{o[1]}"
  when :h then "?#{o[1]}"
  end
end

def dump(path)
  bf = Beambc::BeamFile.read(path)
  puts "module #{bf.module_name}  (#{bf.atoms.size} atoms, #{bf.imports.size} imports, #{bf.exports.size} exports, #{bf.literals.size} literals, #{bf.funs.size} funs)"
  bf.imports.each_with_index { |(m, f, a), i| puts "  import #{i}: #{bf.atom_name(m)}:#{bf.atom_name(f)}/#{a}" }
  bf.exports.each { |f, a, l| puts "  export #{bf.atom_name(f)}/#{a} label #{l}" }
  bf.functions.each do |fn|
    puts "function #{bf.atom_name(fn[:name])}/#{fn[:arity]} entry f#{fn[:entry]}"
    fn[:code].each { |_op, name, ops| puts "    #{name} #{ops.map { |o| operand_s(bf, o) }.join(' ')}".rstrip }
  end
end

def roundtrip(paths)
  bad = 0
  paths.each do |p|
    bf = Beambc::BeamFile.read(p)
    next if bf.encode_code == bf.chunks["Code"]

    bad += 1
    puts "DIFF #{p}"
  end
  puts "#{paths.size - bad} of #{paths.size} round-trip"
  exit(bad.zero? ? 0 : 1)
end

# One line per function: name arity entry-label instruction-count label-count (the header triple included), the shape that
# tests/beambc/oracle.erl prints from beam_disasm:file/1.
def summary(path)
  bf = Beambc::BeamFile.read(path)
  bf.functions.each do |fn|
    n = fn[:header_len] + fn[:code].size
    labels = 2 + fn[:code].count { |_, name, _| name == "label" }
    puts "#{bf.atom_name(fn[:name])} #{fn[:arity]} #{fn[:entry]} #{n} #{labels}"
  end
end

case ARGV.first
when "--dump" then dump(ARGV.fetch(1))
when "--roundtrip" then roundtrip(ARGV.drop(1))
when "--summary" then summary(ARGV.fetch(1))
else
  warn "usage: beambc.rb --dump FILE.beam | --roundtrip FILE.beam..."
  exit 2
end
