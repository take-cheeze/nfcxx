#!/usr/bin/env ruby
# frozen_string_literal: true
#
# Assembles each FILE.s with csky-as and with csky-elf-as and compares the two objects: e_flags, every section's
# header, bytes and relocations, the groups and the symbols. Section and symbol order are not compared.
# Usage: scripts/csky-as-check.rb [-v] [--keep DIR] FILE.s...   (CSKY_PREFIX, CSKY_AS_BIN, CSKY_CPU)
# A first line "# csky-as-flags: ..." gives a file its own assembler flags.
require "tmpdir"
require "open3"
require "etc"

ROOT = File.expand_path("..", __dir__)
PREFIX = ENV["CSKY_PREFIX"].to_s.empty? ? "csky-elf-" : ENV["CSKY_PREFIX"]
OURS = ENV["CSKY_AS_BIN"] || File.join(ROOT, "build/csky/csky-as")

def read_obj(path)
  d = File.binread(path)
  shoff = d[32, 4].unpack1("V")
  flags = d[36, 4].unpack1("V")
  num, strndx = d[48, 4].unpack("vv")
  shdrs = (0...num).map do |i|
    name, type, fl, _addr, off, size, link, info, align, ent = d[shoff + 40 * i, 40].unpack("V10")
    { name_off: name, type: type, flags: fl, off: off, size: size, link: link, info: info, align: align, ent: ent,
      data: type == 8 ? "" : d[off, size] }
  end
  str = ->(tab, o) { tab[o...(tab.index("\0", o))] }
  shdrs.each { |h| h[:name] = str.(shdrs[strndx][:data], h[:name_off]) }
  symtab = shdrs.find { |h| h[:type] == 2 }
  strtab = shdrs[symtab[:link]][:data]
  group_of = {}
  syms = (0...(symtab[:size] / 16)).map do |i|
    name, value, size, info, other, shndx = symtab[:data][16 * i, 16].unpack("VVVCCv")
    { name: str.(strtab, name), value: value, size: size, info: info, other: other, shndx: shndx }
  end
  shdrs.each do |h|
    next unless h[:type] == 17
    sig = syms[h[:info]][:name]
    h[:data].unpack("V*").drop(1).each { |m| group_of[m] = sig }
  end
  seen = Hash.new(0)
  shdrs.each_with_index do |h, i|
    key = h[:type] == 17 ? "group #{syms[h[:info]][:name]}" : [h[:name], group_of[i]].compact.join(" @")
    h[:key] = "#{key}##{seen[key] += 1}"
  end
  where = ->(ndx) { ndx == 0 ? "UND" : ndx == 0xfff1 ? "ABS" : ndx == 0xfff2 ? "COM" : shdrs[ndx][:key] }
  sym_id = lambda do |s|
    name = s[:info] & 15 == 3 ? "" : s[:name]
    [name, where.(s[:shndx]), s[:value], s[:size], s[:info] >> 4, s[:info] & 15, s[:other]]
  end
  sections = {}
  shdrs.each_with_index do |h, i|
    next if i == 0 || [2, 3, 4, 17].include?(h[:type])
    rela = shdrs.find { |r| r[:type] == 4 && r[:info] == i }
    relocs = rela ? rela[:data].unpack("V*").each_slice(3).map { |off, inf, add| [off, inf & 0xff, sym_id.(syms[inf >> 8]), add] } : []
    data = h[:data]
    data = data.sub(/GNU AS [0-9.]+\0/, "csky-as 1.0\0") if h[:name] == ".debug_str"
    sections[h[:key]] = { type: h[:type], flags: h[:flags], align: [h[:align], 1].max, ent: h[:ent], size: h[:size],
                          data: data, relocs: relocs.sort_by(&:first) }
  end
  groups = shdrs.select { |h| h[:type] == 17 }.map { |h| [h[:key], h[:data].unpack("V*").drop(1).map { |m| shdrs[m][:key] }.sort] }
  { flags: flags, sections: sections, groups: groups.sort, symbols: syms.drop(1).map(&sym_id).sort_by(&:inspect) }
end

def differences(a, b)
  out = []
  out << "e_flags" if a[:flags] != b[:flags]
  out << "groups #{a[:groups]} / #{b[:groups]}" if a[:groups] != b[:groups]
  (a[:sections].keys | b[:sections].keys).each do |k|
    x = a[:sections][k]
    y = b[:sections][k]
    next out << "section #{k} only in #{x ? "gas" : "csky-as"}" unless x && y
    %i[type flags align ent size].each { |f| out << "#{k}: #{f} #{x[f]} / #{y[f]}" if x[f] != y[f] }
    if x[:data] != y[:data]
      at = (0...[x[:data].bytesize, y[:data].bytesize].max).find { |i| x[:data].getbyte(i) != y[:data].getbyte(i) }
      lo = [at - 8, 0].max
      out << format("%s: bytes differ at 0x%x: %s / %s", k, at, x[:data].byteslice(lo, 24).unpack1("H*"), y[:data].byteslice(lo, 24).unpack1("H*"))
    end
    next if x[:relocs] == y[:relocs]
    miss = (x[:relocs] - y[:relocs]).first(3)
    extra = (y[:relocs] - x[:relocs]).first(3)
    out << "#{k}: relocations: gas has #{miss}, csky-as has #{extra}"
  end
  miss = a[:symbols] - b[:symbols]
  extra = b[:symbols] - a[:symbols]
  if a[:symbols] != b[:symbols]
    out << "symbols: gas #{a[:symbols].size} csky-as #{b[:symbols].size}; gas only #{miss.first(4)}; csky-as only #{extra.first(4)}"
  end
  out
end

verbose = !ARGV.delete("-v").nil?
at = ARGV.index("--keep")
keep = at && ARGV.slice!(at, 2)[1]
files = ARGV.dup
abort "usage: csky-as-check.rb [-v] FILE.s..." if files.empty?
Dir.mktmpdir("csky-as-check") do |tmp|
  queue = Queue.new
  files.each_with_index { |f, i| queue << [f, i] }
  results = Array.new(files.size)
  Etc.nprocessors.times.map do
    Thread.new do |;f, i|
      while (job = (queue.pop(true) rescue nil))
        f, i = *job
        dir = keep || tmp
        g = File.join(dir, "#{i}.gas.o")
        o = File.join(dir, "#{i}.ours.o")
        src = File.expand_path(f)
        flags = File.foreach(src).any? { |l| l =~ /^\s*\.loc\s.*\bview\b/ } ? ["--gdwarf-5"] : []
        given = File.open(src, &:gets).to_s[/\A# csky-as-flags: (.*)/, 1]
        cpu = given ? given.split : ["-mcpu=#{ENV["CSKY_CPU"] || "ck803"}"]
        _, ge, gs = Open3.capture3("#{PREFIX}as", *cpu, *flags, "-o", g, src)
        _, oe, os = Open3.capture3(OURS, *cpu, *flags, "-o", o, src)
        results[i] =
          if !gs.success? then os.success? ? [:laxer, ge.lines.grep(/Error/).first] : [:both, nil]
          elsif !os.success? then [:error, oe.lines.first]
          else
            d = differences(read_obj(g), read_obj(o))
            d.empty? ? [:same, nil] : [:differ, d]
          end
      end
    end
  end.each(&:join)
  count = Hash.new(0)
  results.each_with_index do |(kind, info), i|
    count[kind] += 1
    case kind
    when :differ then puts "DIFF #{files[i]}", (verbose ? info : info.first(3)).map { |l| "  #{l[0, verbose ? 2000 : 300]}" }
    when :error then puts "FAIL #{files[i]}: #{info}"
    when :laxer then puts "gas refuses, csky-as accepts: #{files[i]}: #{info}" if verbose
    end
  end
  puts "#{count[:same]} identical, #{count[:differ]} differ, #{count[:error]} failed, " \
       "#{count[:both]} refused by both, #{count[:laxer]} refused by gas only"
  exit(count[:differ] + count[:error] == 0 ? 0 : 1)
end
