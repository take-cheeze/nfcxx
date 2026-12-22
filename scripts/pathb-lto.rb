#!/usr/bin/env ruby
# Path B link-time optimization, the link step (docs/notes/pathb-lto.md).
#   scripts/pathb-lto.rb --dir=TMP [--] LINK-COMMAND...
# LINK-COMMAND is the link as the driver would run it (cc OBJECTS LIBRARIES OPTIONS -o OUT). Standard output: the command to
# run instead, one argument per line. In it
#   - the objects that carry their unit's IR (section .nfcxx.lto, written by scripts/pathb-cc.rb --lto) and were compiled with
#     the same code options are merged (scripts/pathb-lto-merge.rb) and compiled again as one module (scripts/pathb-cc.rb
#     --lto-ir): the first of them is replaced by the new object (TMP/ltoN.o) and the others are gone;
#   - the members of an archive that this link takes and that carry IR join that module, and the archive is replaced by a copy
#     without them (TMP/aN/NAME.a). Which members the link takes is the linker's own answer: the command is run once with a
#     link map and --trace, into TMP;
#   - for a program (no -shared, -r, -rdynamic or an option of the linker this script does not know), a definition of the
#     merged module that no other file of the link names, defined or undefined, becomes internal. The other files are the
#     ones the trace names: objects, archives, shared libraries, the C library and the start files.
# Everything else is printed as given. When the merge refuses, or the merged module does not compile, the command is the one
# given and a message on standard error says why: the objects are complete objects.
# Exit status: 0, or 2 for a usage error. NFCXX_LTO_VERBOSE=1: what was merged, left and made internal, on standard error.
# NFCXX_LTO_INTERNALIZE=0: no definition is made internal. NFCXX_LTO_KEEP=DIR: the merged IR and assembly are kept there.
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
  # options that take the next argument, which is then not an input file
  WITH_ARG = %w[-o -L -l -T -u -e -z -x -B -I -isystem -include -Xlinker -MF -MT -MQ --param -aux-info].freeze
  # link options under which a definition nothing else names can be made internal: they do not export the program's symbols
  # and do not name symbols themselves. Any other option turns that step off.
  PLAIN = %w[-pthread -pie -no-pie -static -static-pie -static-libgcc -static-libstdc++ -s -w -g -pipe -m64 -nostartfiles].freeze
  PLAIN_RE = /\A(?:-[LlOgWf]|-std=|-march=|-mtune=|-D|-I)/
  PLAIN_WL = /\A(?:--gc-sections|--no-gc-sections|--as-needed|--no-as-needed|-O\d|--build-id(?:=.*)?|-rpath(?:=.*)?|-rpath-link(?:=.*)?|--enable-new-dtags|--disable-new-dtags|--start-group|--end-group|-z|relro|norelro|now|lazy|noexecstack|defs|--no-undefined|--hash-style=.*|--icf=.*|--strip-all|--strip-debug|-s|-S|--threads(?:=.*)?|--no-threads|--fatal-warnings|--no-fatal-warnings|--color-diagnostics(?:=.*)?|--sort-common|--warn-common|-Bstatic|-Bdynamic|--push-state|--pop-state|-(?:static|dy|dn))\z/

  # The bytes of section NAME of the ELF64 little-endian relocatable file whose content is DATA, or nil
  def elf_section(data, name)
    return nil unless data && data.bytesize >= 64 && data.start_with?("\x7fELF".b) && data.getbyte(4) == 2 && data.getbyte(5) == 1
    shoff = data[40, 8].unpack1("Q<")
    shentsize, shnum, shstrndx = data[58, 6].unpack("S<S<S<")
    return nil if shoff == 0 || shentsize != 64 || shnum == 0 || shstrndx >= shnum || shoff + 64 * shnum > data.bytesize
    entry = ->(i) { data[shoff + 64 * i, 64].unpack("L<L<Q<Q<Q<Q<") }   # name, type, flags, addr, offset, size
    _, _, _, _, stroff, strsize = entry.(shstrndx)
    names = data[stroff, strsize].to_s
    shnum.times do |i|
      nameoff, _type, _flags, _addr, off, size = entry.(i)
      return data[off, size] if names[nameoff, name.bytesize + 1] == "#{name}\0"
    end
    nil
  end

  # [options line, IR text, vector helpers or nil] of an object's bytes when it holds one stored unit; nil for anything else
  # (also an object that ld -r joined from several units). The helpers are the unit's GNU vector helpers, an object's bytes
  # (section .nfcxx.lto.vh): weak hidden functions that the IR calls, which the link needs next to the merged module.
  def stored_unit(data)
    raw = elf_section(data, SECTION)
    return nil if raw.nil? || raw.empty?
    gz = Zlib::GzipReader.new(StringIO.new(raw))
    text = gz.read
    rest = gz.unused
    gz.finish
    return nil unless rest.nil? || rest.empty?   # a second member: more than one unit
    return nil unless text.start_with?(MAGIC)
    line, ir = text.split("\n", 2)
    [line.delete_prefix(MAGIC), ir.to_s, elf_section(data, "#{SECTION}.vh")]
  rescue Zlib::Error
    nil
  end

  # The members of the archive PATH: [[name, offset, size], ...]; nil for a thin archive or another file
  def ar_members(path)
    File.open(path, "rb") do |f|
      return nil unless f.read(8) == "!<arch>\n"
      long = ""
      out = []
      loop do
        h = f.read(60)
        break if h.nil? || h.bytesize < 60
        name = h[0, 16].rstrip
        size = h[48, 10].to_i
        off = f.pos
        if name == "//"
          long = f.read(size).to_s
        elsif name != "/" && name != "/SYM64/"
          name = name =~ %r{\A/(\d+)\z} ? long[Regexp.last_match(1).to_i..].to_s.split("/\n", 2)[0].to_s : name.chomp("/")
          out << [name, off, size]
        end
        f.seek(off + size + (size & 1))
      end
      out
    end
  rescue SystemCallError
    nil
  end

  def note(message)
    warn("nfcxx: -flto: #{message}") if ENV["NFCXX_LTO_VERBOSE"] == "1"
  end

  def real(path)
    File.realpath(path)
  rescue SystemCallError
    File.expand_path(path)
  end

  # The indices of CMD's arguments that are input files (not options, not the argument of one)
  def input_indices(cmd)
    out = []
    skip = true   # the program
    cmd.each_with_index do |a, i|
      if skip then skip = false
      elsif WITH_ARG.include?(a) then skip = true
      elsif !a.start_with?("-") && File.file?(a) then out << i
      end
    end
    out
  end

  # Why no definition may be made internal for this command, or nil
  def export_reason(cmd)
    return "NFCXX_LTO_INTERNALIZE=0" if ENV["NFCXX_LTO_INTERNALIZE"] == "0"
    skip = true
    cmd.each do |a|
      if skip then skip = false
      elsif a == "-o" || a == "-L" || a == "-l" || a == "-z" then skip = true
      elsif !a.start_with?("-") || PLAIN.include?(a) then nil
      elsif a.start_with?("-Wl,")
        bad = a.split(",").drop(1).find { |w| w !~ PLAIN_WL && !w.include?("/") && w !~ /\A\$ORIGIN/ }
        return "the link option #{a}" if bad
      elsif a =~ PLAIN_RE then nil
      else return "the link option #{a}"
      end
    end
    nil
  end

  # Run the link once into DIR with a map and --trace. Returns [files the linker read, {archive => [member, ...]}], or nil when
  # that link fails (the real link then reports why).
  def trace_link(cmd, dir)
    map = File.join(dir, "trace.map")
    out_at = cmd.index("-o")
    probe = cmd.dup
    if out_at then probe[out_at + 1] = File.join(dir, "trace.out")
    else probe.push("-o", File.join(dir, "trace.out"))
    end
    text, st = Open3.capture2e(*probe, "-Wl,--trace", "-Wl,-Map=#{map}")
    return nil unless st.success? && File.file?(map)
    files = {}
    text.each_line do |l|
      l = l.chomp
      l = Regexp.last_match(1) if l =~ /\A\((.+?)\)\S+\z/ || l =~ /\A(.+\.a)\(.+\)\z/
      files[real(l)] = true if File.file?(l)
    end
    taken = {}
    File.binread(map).scan(/(\S+\.a)\(([^()\s]+)\)/) do |ar, member|
      next unless File.file?(ar)
      (taken[real(ar)] ||= {})[member] = true
    end
    [files.keys, taken.transform_values(&:keys)]
  rescue SystemCallError
    nil
  end

  # The symbols the files name (defined or undefined, external): {name => true}, or nil when nm fails on one of them.
  # SKIP: {archive => {member => true}}, the members that are part of the merged module.
  def named_symbols(files, skip)
    names = {}
    files.each do |f|
      head = File.binread(f, 8).to_s
      dynamic = head.start_with?("\x7fELF".b) && File.binread(f, 2, 16).to_s.unpack1("S<") == 3
      next unless dynamic || head.start_with?("\x7fELF".b) || head == "!<arch>\n"   # a linker script names files the trace lists
      text, st = Open3.capture2("nm", dynamic ? "-D" : "-g", "-P", f, err: File::NULL)
      return nil unless st.success? || !text.empty?
      skipped = skip[f] || {}
      on = true
      text.each_line do |l|
        if l =~ /\A.*\[(.+)\]:\s*\z/ then on = !skipped[Regexp.last_match(1)]
        elsif on
          n = l[/\A\S+/].to_s
          names[n.sub(/@.*\z/, "")] = true unless n.empty?
        end
      end
    end
    names
  rescue SystemCallError
    nil
  end

  def merge_cmd(merged, irs, extra = [])
    Open3.capture2(RbConfig.ruby, File.join(ROOT, "scripts", "pathb-lto-merge.rb"), *extra, "-o", merged, *irs)
  end

  def rewrite(cmd, dir)
    FileUtils.mkdir_p(dir)
    inputs = input_indices(cmd)
    objects = inputs.select { |i| cmd[i].end_with?(".o") }
    archives = inputs.select { |i| cmd[i].end_with?(".a") }
    # the units of the command line: {options => [[position, label, IR, [archive, member] or nil], ...]}
    groups = {}
    seen = {}
    objects.each do |i|
      r = real(cmd[i])
      next if seen[r]
      seen[r] = true
      unit = stored_unit(File.binread(cmd[i]))
      (groups[unit[0]] ||= []) << [i, cmd[i], unit[1], nil, unit[2]] if unit
    end
    return cmd if groups.empty? && archives.empty? && cmd.none? { |a| a.start_with?("-l") }

    traced = trace_link(cmd, dir)
    note("the link with a map did not succeed: archives are not looked into and nothing is made internal") unless traced
    files, taken = traced || [[], {}]
    # the archive members this link takes that carry IR
    by_archive = {}
    cmd.each_with_index { |a, i| by_archive[real(a)] ||= i if archives.include?(i) }
    # -lNAME that the linker resolved to an archive: the one traced libNAME.a, when there is exactly one
    cmd.each_with_index do |a, i|
      next unless a =~ /\A-l(.+)\z/ && i > 0 && !WITH_ARG.include?(cmd[i - 1])
      found = taken.keys.select { |f| File.basename(f) == "lib#{Regexp.last_match(1)}.a" }
      next unless found.size == 1 && !by_archive.key?(found[0])
      by_archive[found[0]] = i
      archives << i
    end
    taken.each do |ar, members|
      at = by_archive[ar]
      next unless at   # a start file's or the compiler's own archive: not rewritten
      table = ar_members(ar)
      next unless table && table.map(&:first).uniq.size == table.size   # two members of one name: left alone
      File.open(ar, "rb") do |f|
        table.each do |name, off, size|
          next unless members.include?(name)
          f.seek(off)
          unit = stored_unit(f.read(size))
          (groups[unit[0]] ||= []) << [at, "#{File.basename(ar)}(#{name})", unit[1], [ar, name], unit[2]] if unit
        end
      end
    end

    why_not = export_reason(cmd)
    why_not ||= "the link with a map did not succeed" unless traced
    note("no definition is made internal (#{why_not})") if why_not && !groups.empty?
    replace = {}
    drop = {}
    removed = {}   # archive => [members that joined a module]
    groups.each_with_index do |(flags, members), g|
      members = members.sort_by.with_index { |m, k| [m[0], k] }   # the link's order
      if members.size < 2
        note("#{members[0][1]}: no other object with the same code options to merge it with")
        next
      end
      irs = members.each_with_index.map do |m, k|
        path = File.join(dir, "g#{g}u#{k}.ir")
        File.binwrite(path, m[2])
        path
      end
      merged = File.join(dir, "lto#{g}.ir")
      report, st = merge_cmd(merged, irs)
      lines = report.lines.map(&:chomp)
      joined = members.each_index.select { |k| lines[k].to_s.start_with?("merged ") }
      members.each_with_index do |m, k|
        l = lines[k].to_s
        note(l.start_with?("merged ") ? "#{m[1]}: merged" : "#{m[1]}: left as it is (#{l.sub(/\Aleft [^:]*: /, "")})")
      end
      next unless st.exitstatus == 0
      # the vector helpers of the merged units: objects of their own in the link, after the module's
      helpers = joined.select { |k| members[k][4] }.map do |k|
        path = File.join(dir, "g#{g}u#{k}.vh.o")
        File.binwrite(path, members[k][4])
        path
      end
      unless why_not
        # every file of the link but this module's units says which names must stay external
        skip = {}
        own = {}
        joined.each do |k|
          m = members[k]
          if m[3] then (skip[m[3][0]] ||= {})[m[3][1]] = true
          else own[real(m[1])] = true
          end
        end
        named = named_symbols(files.reject { |f| own[f] } + helpers, skip)
        if named
          list = File.join(dir, "lto#{g}.named")
          File.write(list, named.keys.join("\n") + "\n")
          again = File.join(dir, "lto#{g}i.ir")
          report2, st2 = merge_cmd(again, joined.map { |k| irs[k] }, ["--internalize=#{list}"])
          if st2.exitstatus == 0 && report2.lines.grep(/\Amerged /).size == joined.size
            merged = again
            note("#{report2[/^internal (\d+)/, 1] || 0} definitions made internal")
          end
        else
          note("nm failed on a file of the link: no definition is made internal")
        end
      end
      obj = File.join(dir, "lto#{g}.o")
      cc = ENV["NFCXX_PATHB_CC"].to_s.empty? ? [RbConfig.ruby, File.join(ROOT, "scripts", "pathb-cc.rb")] : [ENV["NFCXX_PATHB_CC"]]
      keep = ENV["NFCXX_LTO_KEEP"].to_s.empty? ? [] : ["--keep=#{ENV["NFCXX_LTO_KEEP"]}"]
      _out, err, cst = Open3.capture3({ "NFCXX_LTO" => "0" }, *cc, "--lto-ir=#{merged}", *flags.split("\x1f"), *keep, "-o", obj)
      unless cst.success? && File.file?(obj)
        warn("nfcxx: -flto: the merged module did not compile (#{err.lines.first.to_s.chomp}); linking the objects as they are")
        next
      end
      joined.each_with_index do |k, n|
        m = members[k]
        (removed[m[3][0]] ||= []) << m[3][1] if m[3]
        if n == 0 then (replace[m[0]] ||= []).push(obj, *helpers)
        elsif m[3].nil? then drop[m[0]] = true
        end
      end
    end
    # an archive some of whose members joined a module: a copy without them takes its place
    copies = {}
    removed.each_with_index do |(ar, members), n|
      copy = File.join(dir, "a#{n}", File.basename(ar))
      FileUtils.mkdir_p(File.dirname(copy))
      FileUtils.cp(ar, copy)
      next copies[ar] = copy if system("ar", "d", copy, *members, err: File::NULL)
      warn("nfcxx: -flto: ar could not rewrite #{ar}; linking the command as it is")
      return cmd
    end
    out = []
    cmd.each_with_index do |a, i|
      if archives.include?(i)
        out.concat(replace[i] || [])
        ar = by_archive.key(i)
        out << (copies[ar] || a)
      elsif replace[i] then out.concat(replace[i])
      elsif !drop[i] then out << a
      end
    end
    out
  end

  def main(argv)
    args = argv.dup
    dir = nil
    dir = args.shift.delete_prefix("--dir=") if args[0].to_s.start_with?("--dir=")
    args.shift if args[0] == "--"
    if dir.nil? || dir.empty? || args.empty?
      warn("usage: pathb-lto.rb --dir=TMP [--] LINK-COMMAND...")
      return 2
    end
    rewrite(args, dir).each { |a| $stdout.write(a, "\n") }
    0
  end
end

exit(PathbLto.main(ARGV)) if $PROGRAM_NAME == __FILE__
