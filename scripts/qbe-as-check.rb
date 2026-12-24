#!/usr/bin/env ruby
# frozen_string_literal: true
#
# Assembles each FILE.s with qbe-as and with GNU as and compares the two objects: every section's header, bytes and
# relocations, the groups and the symbols. Section, symbol and relocation order are not compared, and strings a debug
# section refers to are compared by their text (the producer's differs).
# The reference for macos-* is clang's assembler, for any host.
# Usage: scripts/qbe-as-check.rb [-v] [--arch=x86_64|i386|arm64|riscv64|mingw64|macos-x86_64|macos-arm64] [--allow-refused] [--as-opt=OPT] FILE.s...   (AS, QBE_AS_BIN)
#   A file qbe-as refuses (status 3) that GNU as takes is a failure, unless --allow-refused.
require "tmpdir"
require "open3"
require "etc"

ROOT = File.expand_path("..", __dir__)
ARCH = ARGV.grep(/\A--arch=/).last.to_s.delete_prefix("--arch=").then { |a| a.empty? ? "x86_64" : a }
ARGV.reject! { |a| a.start_with?("--arch=") }
abort "qbe-as-check: --arch is x86_64, i386, arm64, riscv64, mingw64, macos-x86_64 or macos-arm64" unless %w[x86_64 i386 arm64 riscv64 mingw64 macos-x86_64 macos-arm64].include?(ARCH)
host = RbConfig::CONFIG["host_cpu"]
cross = if ARCH == "arm64" && host !~ /aarch64|arm64/ then "aarch64-linux-gnu-as"
        elsif ARCH == "riscv64" && host !~ /riscv64/ then "riscv64-linux-gnu-as"
        elsif ARCH == "mingw64" then "x86_64-w64-mingw32-as"
        elsif ARCH.start_with?("macos") then "clang"
        else "as"
        end
GAS = ENV["AS"].to_s.empty? ? cross : ENV["AS"]
GAS_OPTS = { "macos-x86_64" => %w[-target x86_64-apple-macos11 -c], "macos-arm64" => %w[-target arm64-apple-macos11 -c],
              "x86_64" => ["--64"], "i386" => ["--32"], "riscv64" => %w[-march=rv64imafdc_zicsr_zifencei -misa-spec=20191213] }.fetch(ARCH, [])
# (with -mno-relax: neither relaxation nor compressed instructions, GNU as's default -march)
NO_RELAX = ARCH == "riscv64" && ARGV.include?("--as-opt=-mno-relax")
OURS_OPTS = ARCH.start_with?("macos") ? ["--arch=#{ARCH.delete_prefix("macos-")}", "--format=macho"] : ARCH == "mingw64" ? %w[--arch=x86_64 --format=coff] : ["--arch=#{ARCH}"]
OURS = ENV["QBE_AS_BIN"].to_s.empty? ? File.join(ROOT, "build/qbe-as/qbe-as") : ENV["QBE_AS_BIN"]

# COFF, in the same form
def read_coff(d)
  machine, count, time, at, n, _, flags = d.unpack("vvVVVvv")
  strings = d[(at + 18 * n)..]
  text = ->(o) { strings[o...strings.index("\0", o)] }
  name = ->(b) { b[0] == "/" ? text.(b[1..].to_i) : b.unpack1("Z8") }
  heads = (0...count).map do |i|
    b = d[20 + 40 * i, 40]
    f = b[8..].unpack("VVVVVVvvV")
    { name: name.(b[0, 8]), size: f[2], raw: f[3], rel: f[4], nrel: f[6], flags: f[8] }
  end
  seen = Hash.new(0)
  heads.each { |h| h[:key] = "#{h[:name]}##{seen[h[:name]] += 1}" }
  symbols = {}
  i = 0
  while i < n
    b = d[at + 18 * i, 18]
    value, sec, type, cls, aux = b[8..].unpack("Vs<vCC")
    nm = b[0, 4] == "\0\0\0\0" ? text.(b[4, 4].unpack1("V")) : b.unpack1("Z8")
    more = aux.positive? ? d[at + 18 * (i + 1), 18 * aux] : ""
    more = "" if type == 0x20 # (GNU as gives the first function of a file one of zeros)
    symbols[i] = [nm, sec.positive? ? heads[sec - 1][:key] : sec, value, type, cls, more]
    i += 1 + aux
  end
  sections = heads.to_h do |h|
    relocs = (0...h[:nrel]).map { |k| d[h[:rel] + 10 * k, 10].unpack("VVv") }.map { |off, s, type| [off, type, symbols[s].first(4)] }
    [h[:key], { type: 0, flags: h[:flags], align: 0, ent: 0, size: h[:size], data: h[:raw].zero? ? "" : d[h[:raw], h[:size]], relocs: relocs.sort_by { |r| r.first(2) } }]
  end
  { ident: [machine, time, flags], sections: sections, groups: [], symbols: symbols.values.sort_by(&:inspect) }
end

# Mach-O, in the same form
def read_macho(d)
  head = d[0, 32].unpack("V8")
  at = 32
  heads = []
  symbols = []
  other = []
  head[4].times do
    cmd, size = d[at, 8].unpack("VV")
    case cmd
    when 0x19
      other << [cmd, size, d[at + 24, 8].unpack1("Q<"), d[at + 48, 8].unpack1("Q<"), d[at + 56, 16]]
      d[at + 64, 4].unpack1("V").times do |i|
        b = d[at + 72 + 80 * i, 80]
        addr, len, off, align, rel, nrel, flags, *more = b[32..].unpack("Q<Q<VVVVV3")
        heads << { name: b[0, 32].unpack("Z16Z16").reverse.join(","), addr: addr, size: len, off: off, align: align, rel: rel, nrel: nrel, flags: flags, more: more }
      end
    when 2
      symoff, n, stroff, strsize = d[at + 8, 16].unpack("V4")
      strings = d[stroff, strsize]
      symbols = (0...n).map do |i|
        name, type, sect, desc, value = d[symoff + 16 * i, 16].unpack("VCCvQ<")
        [strings[name...strings.index("\0", name)], type, sect, desc, value]
      end
      other << [cmd]
    else other << [cmd, d[at, size]]
    end
    at += size
  end
  sections = heads.to_h do |h|
    relocs = (0...h[:nrel]).map do |k|
      off, w = d[h[:rel] + 8 * k, 8].unpack("VV")
      [off, w >> 24, w[27] == 1 ? symbols[w & 0xffffff] : w & 0xffffff]
    end
    [h[:name], { type: h[:addr], flags: h[:flags], align: h[:align], ent: h[:more], size: h[:size], data: h[:off].zero? ? "" : d[h[:off], h[:size]], relocs: relocs }]
  end
  { ident: [head, other], sections: sections, groups: [], symbols: symbols }
end

def read_obj(path)
  d = File.binread(path)
  return read_coff(d) if ARCH == "mingw64"
  return read_macho(d) if ARCH.start_with?("macos")
  e32 = d.getbyte(4) == 1
  shoff = e32 ? d[32, 4].unpack1("V") : d[40, 8].unpack1("Q<")
  num, strndx = d[e32 ? 48 : 60, 4].unpack("vv")
  shdrs = (0...num).map do |i|
    name, type, fl, _addr, off, size, link, info, align, ent = (e32 ? d[shoff + 40 * i, 40].unpack("V*") : d[shoff + 64 * i, 64].unpack("VVQ<4VVQ<2"))
    { name_off: name, type: type, flags: fl, size: size, link: link, info: info, align: align, ent: ent,
      data: type == 8 ? "" : d[off, size] }
  end
  str = ->(tab, o) { tab[o...(tab.index("\0", o))] }
  shdrs.each { |h| h[:name] = str.(shdrs[strndx][:data], h[:name_off]) }
  symtab = shdrs.find { |h| h[:type] == 2 }
  strtab = symtab ? shdrs[symtab[:link]][:data] : ""
  syms = (0...(symtab ? symtab[:size] / (e32 ? 16 : 24) : 0)).map do |i|
    if e32
      name, value, size, info, other, shndx = symtab[:data][16 * i, 16].unpack("VVVCCv")
    else
      name, info, other, shndx, value, size = symtab[:data][24 * i, 24].unpack("VCCvQ<Q<")
    end
    { name: str.(strtab, name), value: value, size: size, info: info, other: other, shndx: shndx }
  end
  group_of = {}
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
    [s[:info] & 15 == 3 ? "" : s[:name], where.(s[:shndx]), s[:value], s[:size], s[:info] >> 4, s[:info] & 15, s[:other]]
  end
  ids = syms.map(&sym_id)
  sections = {}
  relas = {}
  shdrs.each { |r| relas[r[:info]] = r if [4, 9].include?(r[:type]) }
  shdrs.each_with_index do |h, i|
    next if i == 0 || [2, 3, 4, 9, 17].include?(h[:type])
    entries = relas[i] ? relas[i][:data].unpack(e32 ? "V*" : "Q<*").each_slice(e32 ? 2 : 3).to_a : []
    relocs = entries.map do |off, inf, add|
      # (REL: the addend is in the section's bytes, which are compared)
      inf = (inf >> 8) << 32 | (inf & 255) if e32
      s = syms[inf >> 32]
      add = e32 ? 0 : [add].pack("Q<").unpack1("q<")
      add = h[:data][off, 4].unpack1("V") if e32 && h[:type] != 8 && s[:info] & 15 == 3 && shdrs[s[:shndx]][:name] == ".debug_str"
      if s[:info] & 15 == 3 && shdrs[s[:shndx]][:name] == ".debug_str"
        text = str.(shdrs[s[:shndx]][:data], add)
        [off, inf & 0xffffffff, :string, text.sub(/\A(GNU AS|qbe-as) [0-9.]+\z/, "producer")]
      else
        [off, inf & 0xffffffff, ids[inf >> 32], add]
      end
    end
    data = h[:data]
    if e32 # the offsets of strings, which are compared as such
      data = data.dup
      relocs.each { |off, _, kind| data[off, 4] = "\0\0\0\0" if kind == :string }
    end
    size = h[:size]
    if h[:name] == ".debug_str"
      data = data.sub(/(GNU AS|qbe-as) [0-9.]+\0/, "producer\0")
      size = data.bytesize
    end
    sections[h[:key]] = { type: h[:type], flags: h[:flags], align: [h[:align], 1].max, ent: h[:ent], size: size,
                          data: data, relocs: relocs.sort_by { |r| r.first(2) } }
  end
  groups = shdrs.select { |h| h[:type] == 17 }.map { |h| [h[:key], h[:data].unpack("V*").drop(1).map { |m| shdrs[m][:key] }.sort] }
  { ident: d[0, 16], sections: sections, groups: groups.sort, symbols: symtab ? ids.drop(1).sort_by(&:inspect) : [["no .symtab"]] }
end

# riscv64: gas gives a distance between two .cfi_* to the linker (R_RISCV_SET* and SUB*) when a fragment of its own ends between them, and one
# also ends where its buffer is full. Such a pair says nothing when no code between the two can change its size. Takes those that only
# gas has out of A, with their symbols.
SHRINKS = [18, 19, 23, 26, 29, 32, 43].freeze # R_RISCV_CALL, CALL_PLT, PCREL_HI20, HI20, TPREL_HI20, TPREL_ADD, ALIGN
def drop_fixed_distances(a, b)
  frames = a[:sections][".eh_frame#1"]
  ours = b[:sections][".eh_frame#1"]
  return unless frames && ours
  extra = frames[:relocs] - ours[:relocs]
  pairs = extra.filter_map { |x| (y = { 53 => 52, 54 => 37, 55 => 38, 56 => 39 }[x[1]]) && [extra.find { |r| r[0] == x[0] && r[1] == y }, x] }
  pairs.select! do |pair|
    next false unless pair[0] && pair.all? { |r| r[3] == 0 }
    from, to = pair.map { |r| r[2] }
    next true if from == to # (a distance of 0 has no instruction, but gas leaves the pair where the next one is)
    next false unless from[1] == to[1] && ours[:relocs].none? { |r| r[0] == pair[0][0] }
    a[:sections][from[1]][:relocs].none? { |off, type| SHRINKS.include?(type) && off >= from[2] && off < to[2] }
  end
  pairs.flatten(1).each do |r|
    frames[:relocs].delete(r)
    at = a[:symbols].index(r[2])
    a[:symbols].delete_at(at) if at && a[:symbols].count(r[2]) > b[:symbols].count(r[2])
  end
end

def differences(a, b)
  out = []
  drop_fixed_distances(a, b) if ARCH == "riscv64"
  out << "e_ident" if a[:ident] != b[:ident]
  out << "groups #{a[:groups] - b[:groups]} / #{b[:groups] - a[:groups]}" if a[:groups] != b[:groups]
  (a[:sections].keys | b[:sections].keys).each do |k|
    x = a[:sections][k]
    y = b[:sections][k]
    next out << "section #{k} only in #{x ? "gas" : "qbe-as"}" unless x && y
    %i[type flags align ent size].each { |f| out << "#{k}: #{f} #{x[f]} / #{y[f]}" if x[f] != y[f] }
    if x[:data] != y[:data]
      at = (0...[x[:data].bytesize, y[:data].bytesize].max).find { |i| x[:data].getbyte(i) != y[:data].getbyte(i) }
      lo = [at - 8, 0].max
      out << format("%s: bytes differ at 0x%x: %s / %s", k, at, x[:data].byteslice(lo, 24).to_s.unpack1("H*"), y[:data].byteslice(lo, 24).to_s.unpack1("H*"))
    end
    next if x[:relocs] == y[:relocs]
    out << "#{k}: relocations: gas has #{(x[:relocs] - y[:relocs]).first(3)}, qbe-as has #{(y[:relocs] - x[:relocs]).first(3)}"
  end
  if a[:symbols] != b[:symbols]
    out << "symbols: gas #{a[:symbols].size} qbe-as #{b[:symbols].size}; gas only #{(a[:symbols] - b[:symbols]).first(4)}; " \
           "qbe-as only #{(b[:symbols] - a[:symbols]).first(4)}"
  end
  out
end

verbose = !ARGV.delete("-v").nil?
allow = !ARGV.delete("--allow-refused").nil?
opts, files = ARGV.partition { |a| a.start_with?("--as-opt=") }
opts = opts.map { |a| a.delete_prefix("--as-opt=") }
abort "usage: qbe-as-check.rb [-v] [--arch=x86_64|i386|arm64|riscv64|mingw64] [--allow-refused] [--as-opt=OPT] FILE.s..." if files.empty?
abort "qbe-as-check: no #{OURS} (scripts/qbe-as.rb builds it)" unless File.executable?(OURS)
Dir.mktmpdir("qbe-as-check") do |tmp|
  queue = Queue.new
  files.each_with_index { |f, i| queue << [f, i] }
  results = Array.new(files.size)
  check = lambda do |src, i|
    g = File.join(tmp, "#{i}.gas.o")
    o = File.join(tmp, "#{i}.ours.o")
    ge, gs = Open3.capture2e(GAS, *(NO_RELAX ? [] : GAS_OPTS), *opts, "-o", g, src)
    oe, os = Open3.capture2e(OURS, *OURS_OPTS, *opts, "-o", o, src)
    next [:error, "status #{os.exitstatus || "signal #{os.termsig}"}: #{oe.lines.first}"] unless os.success? || os.exitstatus == 3
    next os.success? ? [:laxer, ge.lines.grep(/error/i).first] : [:both, nil] unless gs.success?
    next [:refused, oe.lines.first] unless os.success?
    d = differences(read_obj(g), read_obj(o))
    d.empty? ? [:same, nil] : [:differ, d]
  ensure
    [g, o].each { |f| File.delete(f) if File.exist?(f) }
  end
  Etc.nprocessors.times.map do
    Thread.new do
      while (job = (queue.pop(true) rescue nil))
        results[job[1]] = check.(File.expand_path(job[0]), job[1])
      end
    end
  end.each(&:join)
  count = Hash.new(0)
  results.each_with_index do |(kind, info), i|
    count[kind] += 1
    case kind
    when :differ then puts "DIFF #{files[i]}", (verbose ? info : info.first(3)).map { |l| "  #{l[0, verbose ? 2000 : 400]}" }
    when :error then puts "FAIL #{files[i]}: #{info}"
    when :refused then puts "refused #{files[i]}: #{info}" if verbose || !allow
    when :laxer then puts "gas refuses, qbe-as accepts: #{files[i]}: #{info}"
    end
  end
  puts "#{count[:same]} identical, #{count[:differ]} differ, #{count[:error]} failed, #{count[:refused]} refused, " \
       "#{count[:both]} refused by both, #{count[:laxer]} refused by gas only"
  exit(count[:differ] + count[:error] + count[:laxer] + (allow ? 0 : count[:refused]) == 0 ? 0 : 1)
end
