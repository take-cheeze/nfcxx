#!/usr/bin/env ruby
# Path B link-time optimization, the link step (docs/notes/pathb-lto.md).
#   scripts/pathb-lto.rb --dir=TMP [--] LINK-ARG...
# Among LINK-ARG, the objects that carry their unit's IR (section .nfcxx.lto, written by scripts/pathb-cc.rb --lto) and were
# compiled with the same code options are merged (scripts/pathb-lto-merge.rb) and compiled again as one module
# (scripts/pathb-cc.rb --lto-ir), so the inliner works across units. Standard output: the link arguments, one per line, where
# the first merged object is replaced by the new object (TMP/ltoN.o) and the other merged ones are gone. Everything else is
# printed as given: options, libraries, archives, objects without IR, and the objects of a group whose merge or compile did not
# work (a message on standard error says why; they are complete objects, so the link is then the link without -flto).
# Exit status: 0, or 2 for a usage error. NFCXX_LTO_VERBOSE=1: what was merged and what was left, on standard error.
require "rbconfig"
require "open3"
require "zlib"
require "stringio"
require "fileutils"

module PathbLto
  module_function

  ROOT = File.expand_path("..", __dir__)
  SECTION = ".nfcxx.lto"
  MAGIC = "nfcxx-lto 1 "

  # The bytes of section NAME of the ELF64 little-endian relocatable file PATH, or nil
  def elf_section(path, name)
    File.open(path, "rb") do |f|
      head = f.read(64)
      return nil unless head && head.bytesize == 64 && head.start_with?("\x7fELF".b) && head.getbyte(4) == 2 && head.getbyte(5) == 1
      shoff = head[40, 8].unpack1("Q<")
      shentsize, shnum, shstrndx = head[58, 6].unpack("S<S<S<")
      return nil if shoff == 0 || shentsize != 64 || shnum == 0 || shstrndx >= shnum
      f.seek(shoff)
      table = f.read(64 * shnum)
      return nil unless table && table.bytesize == 64 * shnum
      entry = ->(i) { table[64 * i, 64].unpack("L<L<Q<Q<Q<Q<") }   # name, type, flags, addr, offset, size
      _, _, _, _, stroff, strsize = entry.(shstrndx)
      f.seek(stroff)
      names = f.read(strsize).to_s
      shnum.times do |i|
        nameoff, _type, _flags, _addr, off, size = entry.(i)
        next unless names[nameoff, name.bytesize + 1] == "#{name}\0"
        f.seek(off)
        return f.read(size)
      end
    end
    nil
  rescue SystemCallError
    nil
  end

  # [flags, IR text] of an object with one stored unit; nil for any other file (also an object that ld -r joined from several)
  def stored_unit(path)
    return nil unless path.end_with?(".o") && File.file?(path)
    raw = elf_section(path, SECTION)
    return nil if raw.nil? || raw.empty?
    io = StringIO.new(raw)
    gz = Zlib::GzipReader.new(io)
    text = gz.read
    rest = gz.unused
    gz.finish
    return nil unless rest.nil? || rest.empty?   # a second member: more than one unit
    return nil unless text.start_with?(MAGIC)
    line, ir = text.split("\n", 2)
    [line.delete_prefix(MAGIC), ir.to_s]
  rescue Zlib::Error
    nil
  end

  def note(message)
    warn("nfcxx: -flto: #{message}") if ENV["NFCXX_LTO_VERBOSE"] == "1"
  end

  def rewrite(args, dir)
    FileUtils.mkdir_p(dir)
    groups = {}
    seen = {}
    args.each_with_index do |a, i|
      next if a.start_with?("-")
      unit = stored_unit(a)
      next unless unit
      real = File.realpath(a)
      next if seen[real]
      seen[real] = true
      (groups[unit[0]] ||= []) << [i, a, unit[1]]
    end
    replace = {}
    drop = {}
    groups.each_with_index do |(flags, members), g|
      if members.size < 2
        note("#{members[0][1]}: no other object with the same code options to merge it with")
        next
      end
      irs = members.each_with_index.map do |(_i, _a, ir), k|
        path = File.join(dir, "g#{g}u#{k}.ir")
        File.binwrite(path, ir)
        path
      end
      merged = File.join(dir, "lto#{g}.ir")
      report, st = Open3.capture2(RbConfig.ruby, File.join(ROOT, "scripts", "pathb-lto-merge.rb"), "-o", merged, *irs)
      lines = report.lines.map(&:chomp)
      lines.each_with_index do |l, k|
        name = members[k] ? members[k][1] : "?"
        note(l.start_with?("merged ") ? "#{name}: merged" : "#{name}: left as it is (#{l.sub(/\Aleft [^:]*: /, "")})")
      end
      next unless st.exitstatus == 0
      obj = File.join(dir, "lto#{g}.o")
      cc = ENV["NFCXX_PATHB_CC"].to_s.empty? ? [RbConfig.ruby, File.join(ROOT, "scripts", "pathb-cc.rb")] : [ENV["NFCXX_PATHB_CC"]]
      keep = ENV["NFCXX_LTO_KEEP"].to_s.empty? ? [] : ["--keep=#{ENV["NFCXX_LTO_KEEP"]}"]
      _out, err, cst = Open3.capture3({ "NFCXX_LTO" => "0" }, *cc, "--lto-ir=#{merged}", *flags.split("\x1f"), *keep, "-o", obj)
      unless cst.success? && File.file?(obj)
        warn("nfcxx: -flto: the merged module did not compile (#{err.lines.first.to_s.chomp}); linking the objects as they are")
        next
      end
      joined = members.each_index.select { |k| lines[k].to_s.start_with?("merged ") }
      joined.each_with_index do |k, n|
        if n == 0 then replace[members[k][0]] = obj
        else drop[members[k][0]] = true
        end
      end
    end
    out = []
    args.each_with_index do |a, i|
      next if drop[i]
      out << (replace[i] || a)
    end
    out
  end

  def main(argv)
    args = argv.dup
    dir = nil
    dir = args.shift.delete_prefix("--dir=") if args[0].to_s.start_with?("--dir=")
    args.shift if args[0] == "--"
    if dir.nil? || dir.empty?
      warn("usage: pathb-lto.rb --dir=TMP [--] LINK-ARG...")
      return 2
    end
    rewrite(args, dir).each { |a| $stdout.write(a, "\n") }
    0
  end
end

exit(PathbLto.main(ARGV)) if $PROGRAM_NAME == __FILE__
