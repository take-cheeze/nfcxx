#!/usr/bin/env ruby
# Link-time optimization of CUDA device code (-flto; docs/notes/cuda-lto.md): the part of a link that compiles the device
# code of .cu units together. scripts/pathb-lto.rb and scripts/gcc-cc.rb (the links of the two back ends) call it.
#
# An object that nfcxx -flto made of a .cu file has the unit's device IR in the section .nfcxx.lto.cu
# (scripts/nfcxx-cuda-device.rb, lto_payload). A unit whose device code is whole has its image too, and stays as it is. One
# that calls functions of other units, or a slim one, has none ("link"). For those units, this step
#   1. finds the units that define what they call, and what those call, among the link's objects and the archive members it takes;
#   2. merges each set of units that belong together (scripts/pathb-lto-merge.rb --device), and compiles the kernels of its
#      "link" units from the merged module: the IR passes, so the inliner works across the units, PTX, ptxas;
#   3. writes one object with the images and, for each "link" unit, the names of its kernels there (__nfcxx_cuda_lto_ID,
#      read by lib/cuda/nfcxx_cuda.h when the program starts).
# The object is added to the link.
#
# A device variable (__device__, __constant__) is one object for all the units that name it, so a unit that has one is a "link"
# unit too, and the units that name a variable are always of one set.
#
#   ruby scripts/pathb-lto-cuda.rb --dlink -o OUT.o FILE.o|LIB.a|-lNAME|-LDIR...   nvcc's separate device link (nfcxx-cuda -dlink):
#                  the object alone, for a host link that nfcxx does not do
#
# NFCXX_LTO_CACHE=DIR (or NFCXX_CACHE): the images of a set of units are kept there (DIR/cu-device).
# NFCXX_LTO_VERBOSE=1: what was compiled together, on standard error. NFCXX_LTO_KEEP=DIR: the merged IR and the PTX are kept.
require "digest"
require "fileutils"
require "etc"
require "open3"
require "rbconfig"
require "set"
require "stringio"
require "zlib"
require_relative "pathb-lto" unless defined?(PathbLto)   # (it may be the program itself)
require_relative "pathb-lto-merge"
require_relative "nfcxx-cuda-device"

module PathbLtoCuda
  module_function

  SECTION = ".nfcxx.lto.cu"
  DONE = "#{SECTION}.done"   # in the object this step makes: a link that has one went through it (Path B's cc is gcc-cc.rb)
  NEEDS = "__nfcxx_cuda_link_with_flto"
  NAME = /"((?:[^"\\]|\\.)*)"/

  # A unit of the link. spare: of an archive member that the link does not take; the first one that defines a device function no
  # unit of the link defines is used for it, as the linker does for host functions (which it cannot do here: the host code of a
  # device function is never called). whole: it has its image. defs: {function => :strong or :weak or :static}; refs: the functions it names.
  # vars: its device variables; defs and refs have them too.
  Unit = Struct.new(:label, :id, :whole, :settings, :kernels, :vars, :ir, :defs, :refs, :spare) do
    # its kernels are compiled by the link
    def wants? = !whole && !spare && !(kernels.empty? && vars.empty?)
  end

  class Failed < StandardError; end

  # The units in an object's bytes; several when ld -r joined it (a gzip member each)
  def units_of(data, label)
    return [] unless data&.include?("#{SECTION}\0")
    raw = PathbLto.elf_section(data, SECTION)
    return [] if raw.nil? || raw.empty?
    io = StringIO.new(raw)
    out = []
    until io.eof?
      gz = Zlib::GzipReader.new(io)
      text = gz.read
      rest = gz.unused
      gz.finish
      io.pos -= rest.bytesize if rest
      io.pos += 1 while raw.getbyte(io.pos) == 0
      line, settings, kernels, vars, ir = text.split("\n", 5)
      m = /\Anfcxx-lto-cu 2 (\h+) (whole|link)\z/.match(line.to_s)
      raise Failed, "#{label}: its device IR is of another version of nfcxx" unless m
      out << Unit.new(label, m[1], m[2] == "whole", settings, kernels.split("\x1f"), vars.split("\x1f"), ir.to_s, nil, nil, false)
    end
    out
  rescue Zlib::Error => e
    raise Failed, "#{label}: its device IR cannot be read (#{e.message})"
  end

  # The archives of the command: by path, and -lNAME where the -L directories (in order) have no shared library first
  def archives(cmd)
    dirs = cmd.each_with_index.filter_map { |a, i| a == "-L" ? cmd[i + 1] : a[/\A-L(.+)/, 1] }
    found = PathbLto.input_indices(cmd).map { |i| cmd[i] }.select { |f| f.end_with?(".a") }
    cmd.each do |a|
      name = a[/\A-l([^:].*)/, 1] or next
      dir = dirs.find { |d| File.file?("#{d}/lib#{name}.so") || File.file?("#{d}/lib#{name}.a") }
      found << "#{dir}/lib#{name}.a" if dir && !File.file?("#{dir}/lib#{name}.so")
    end
    found.uniq
  end

  # The units of the link: its objects', those of the archive members that it takes, then the spare ones
  # (DLINK: there is no host link to ask; every member can be a part of it)
  def collect(cmd, dir, dlink: false)
    objects = PathbLto.input_indices(cmd).map { |i| cmd[i] }.select { |f| f.end_with?(".o") }.uniq { |f| PathbLto.real(f) }
    units = []
    objects.each do |f|
      data = File.binread(f)
      return [] if data.include?("#{DONE}\0")
      units.concat(units_of(data, f))
    end
    in_archives = archives(cmd).filter_map do |ar|
      us = (PathbLto.ar_members(ar) || []).filter_map do |entry|
        got = units_of(PathbLto.ar_read(ar, entry), "#{File.basename(ar)}(#{File.basename(entry[0])})")
        [entry[0], got] unless got.empty?
      end
      [ar, us] unless us.empty?
    end
    if dlink
      in_archives.each { |_, us| us.each { |_, got| units.concat(got) } }
    elsif !in_archives.empty?
      traced = PathbLto.trace_link(cmd, File.join(dir, "cu-trace").tap { |d| FileUtils.mkdir_p(d) })
      unless traced
        # (the link itself says why; a member it takes must not be without its device code if it does succeed)
        PathbLto.note("the link with a map did not succeed: the kernels of all archive members are compiled")
        in_archives.each { |_, us| us.each { |_, got| units.concat(got) } }
        return units.uniq(&:id)
      end
      _files, taken, included = traced
      spare = []
      in_archives.each do |ar, us|
        members = taken[PathbLto.real(ar)] || []
        us.each do |name, got|
          own = PathbLto.real(File.expand_path(name, File.dirname(ar)))   # (a thin archive's member is a file)
          if members.include?(name) || members.include?(File.basename(name)) || included[own] then units.concat(got)
          else spare.concat(got.each { |u| u.spare = true })
          end
        end
      end
      units.concat(spare)
    end
    # (two objects of one ID have the same code and kernels: one entry serves both)
    units.uniq(&:id)
  end

  # What the unit defines and names. The linkage is the merge's reading of the form.
  def scan(unit)
    return if unit.defs
    unit.defs = {}
    PathbLtoMerge.split_forms(unit.ir).each do |f|
      if f.start_with?("(function ") then unit.defs[f[NAME, 1]] = PathbLtoMerge.function_linkage(f)
      elsif f.start_with?("(global ")
        head = f[/\A[^\n]*/].gsub(PathbLtoMerge::STRING, "S")
        next if head.include?(" (extern)")
        unit.defs[f[NAME, 1]] = head.include?(" (static)") ? :static : head.include?(" (weak") ? :weak : :strong
      end
    end
    unit.refs = unit.ir.scan(/[&@]#{NAME}/).flatten.to_set
  end

  # The sets of units to compile together: each "link" unit with the units it reaches
  def components(units)
    units.each { |u| scan(u) }
    definers = Hash.new { |h, k| h[k] = [] }
    units.each { |u| u.defs.each { |n, linkage| definers[n] << u if linkage != :static } }
    parent = {}
    root = lambda do |u|
      u = parent[u.id] while parent[u.id]
      u
    end
    seen = {}
    work = units.select(&:wants?)
    work.each { |u| seen[u.id] = u }
    join = lambda do |u, d|
      work << d unless seen[d.id]
      seen[d.id] = d
      a = root.(u)
      b = root.(d)
      parent[b.id] = a unless a.equal?(b)
    end
    until work.empty?
      u = work.shift
      # an inline variable: one object, whichever unit's definition is kept
      u.vars.each { |v| definers[v].each { |d| join.(u, d) unless d.spare } if u.defs[v] == :weak }
      u.refs.each do |n|
        next if u.defs.key?(n) || !definers.key?(n)
        strong = definers[n].select { |d| d.defs[n] != :weak && !d.spare }
        if strong.size > 1
          raise Failed, "#{u.label} #{u.ir.include?("&\"#{n}\"") ? "calls the device function" : "uses the device variable"} #{demangle(n)}, which #{strong.map(&:label).join(" and ")} define"
        end
        d = strong[0] || definers[n][0]   # (the spare ones are last, in the order of the command)
        join.(u, d)
      end
    end
    units.select { |u| seen[u.id] }.group_by { |u| root.(u).id }.values
  end

  def demangle(name)
    out, st = Open3.capture2("c++filt", name)
    st.success? ? out.chomp : name
  rescue SystemCallError
    name
  end

  # The merged module of UNITS into DIR: [its file, {[unit's index, name] => its name there}]
  def merge(units, dir)
    files = units.each_with_index.map do |u, k|
      File.join(dir, "u#{k}.ir").tap { |f| File.binwrite(f, u.ir) }
    end
    return [files[0], {}] if units.size == 1
    keep = File.join(dir, "kernels")
    File.write(keep, units.select(&:wants?).flat_map(&:kernels).concat(units.flat_map(&:vars)).uniq.map { |k| "#{k}\n" }.join)
    merged = File.join(dir, "merged.ir")
    renames = File.join(dir, "renames")
    out, st = Open3.capture2e(RbConfig.ruby, File.join(__dir__, "pathb-lto-merge.rb"), "--device", "--internalize=#{keep}",
                              "--renames=#{renames}", "-o", merged, *files)
    left = out.lines.grep(/\Aleft /).map { |l| l.chomp.sub(%r{\Aleft .*?u(\d+)\.ir: }) { "#{units[$1.to_i].label}: " } }
    raise Failed, "the device code cannot be merged (#{(left.empty? ? [out.lines.first.to_s.chomp] : left).join("; ")})" unless st.success? && left.empty?
    names = File.readlines(renames, chomp: true).to_h { |l| k, a, b = l.split("\t"); [[k.to_i, a], b] }
    [merged, names]
  end

  # Compile UNITS as one module. Returns [the image files, [[unit, its kernels, its variables], ...]], each a list of
  # [name, its name in the image, image] (a __constant__ variable: one for each image that has a copy).
  def compile(units, dir, jobs)
    FileUtils.mkdir_p(dir)
    wanting = units.select(&:wants?)
    ir, names = merge(units, dir)
    table = wanting.map do |u|
      at = units.index { |x| x.equal?(u) }
      [u, *[u.kernels, u.vars].map { |list| list.map { |k| [k, names[[at, k]] || k] } }]
    end
    # (a spare unit's variables too: the emitter has to know which objects are variables)
    vars = units.each_with_index.flat_map { |u, at| u.vars.map { |v| names[[at, v]] || v } }.uniq
    missing = undefined_variable(ir, units) and raise Failed, missing
    settings = units[0].settings.split("\x1f").to_h { |s| s.split("=", 2) }
    ir_opt = settings.delete("IR_OPT")
    env = ENV.to_h.merge("NFCXX_CUDA_TARGET" => "nvidia").merge(settings, "NFCXX_LTO" => "1", "NFCXX_KEEP_DEVICE_IR" => "",
                         "NFCXX_PTXAS_JOBS" => ENV["NFCXX_PTXAS_JOBS"] || jobs.to_s, "NFCXX_EMIT_JOBS" => ENV["NFCXX_EMIT_JOBS"] || jobs.to_s,
                         "NFCXX_IR_OPT_JOBS" => ENV["NFCXX_IR_OPT_JOBS"] || jobs.to_s)
    plan = CudaDevicePlan.new(root: PathbLto::ROOT, tmp: dir, env: env, files: [], dirs: [], live: true, exec: true, cflags: [],
                              kernels: [], groups: [], compile: false, ir_opt: ir_opt, src: "link.cu", copy: "#{dir}/link.cpp",
                              cache_dir: cache_dir,
                              append_src_dir: false)
    err = File.join(dir, "errors")
    FileUtils.cp(ir, "#{dir}/device.ir")
    images, index = plan.link_images("#{dir}/device.ir", table.flat_map { |_, ks| ks.map(&:last) }, vars, dir, err)
    keep(units, dir)
    raise Failed, why(File.exist?(err) ? File.read(err) : "", wanting, units) unless images
    PathbLto.note("device code compiled together: #{units.map(&:label).join(", ")} (#{table.sum { |_, ks| ks.size }} kernels#{", #{vars.size} variables" unless vars.empty?})")
    [images, table.map { |u, *lists| [u, *lists.map { |ks| ks.flat_map { |k, n| [*index.fetch(n)].map { |i| [k, n, i] } } }] }]
  end

  def cache_dir = [ENV["NFCXX_LTO_CACHE"], ENV["NFCXX_CACHE"]].find { |d| !d.to_s.empty? }

  # The message for a variable that the merged module IR names and does not define, or nil
  def undefined_variable(ir, units)
    text = File.binread(ir)
    name = text.scan(/^\(global #{NAME}[^\n]* \(extern\)/).flatten.find { |n| text.include?("@\"#{n}\"") } or return nil
    users = units.select { |u| u.refs.include?(name) }.map(&:label)
    "undefined device variable #{demangle(name)} (used in #{users.join(", ")}): no unit of the link compiled with -flto and the " \
      "same device options defines it"
  end

  # TEXT: the messages; WANTING: the units whose kernels were compiled; UNITS: all of the module
  def why(text, wanting, units)
    who = wanting.map(&:label).join(", ")
    if (name = text[/^refused: call of (\S+) \(not a function of this module/, 1])
      callers = units.select { |u| u.refs.include?(name) }.map(&:label)
      return "undefined device function #{demangle(name)}#{" (called in #{callers.join(", ")})" unless callers.empty?}: no unit of " \
             "the link compiled with -flto and the same device options defines it"
    end
    "the device code of #{who} did not compile: #{text.lines.grep(/refused|error/i).first(3).map(&:chomp).join("; ")}"
  end

  def keep(units, dir)
    to = ENV["NFCXX_LTO_KEEP"].to_s
    return if to.empty?
    to = File.join(to, "cuda-#{units[0].id}")
    FileUtils.mkdir_p(to)
    FileUtils.cp([*Dir["#{dir}/merged.ir"], *Dir["#{dir}/device.ir"], *Dir["#{dir}/groups/*"]], to)
  end

  # The assembly of the link's object (the structures of lib/cuda/nfcxx_cuda.h). The names are hidden: they are of this output.
  def assembly(parts)
    images = parts.flat_map(&:first)
    s = +"\t.section .rodata\n"
    images.each_with_index do |f, i|
      s << "\t.balign 16\n.Limage#{i}:\n\t.incbin \"#{f.gsub(/["\\]/) { "\\#{$&}" }}\"\n"
      s << "\t.byte 0\n" if f.end_with?(".ptx")   # (PTX is read as a C string)
    end
    s << "\t.globl #{NEEDS}\n\t.hidden #{NEEDS}\n\t.type #{NEEDS}, @object\n#{NEEDS}:\n\t.byte 1\n\t.size #{NEEDS}, 1\n"
    s << "\t.local .Llibraries\n\t.comm .Llibraries,#{8 * [images.size, 1].max},8\n"
    strings = {}
    str = ->(t) { strings[t] ||= ".Lname#{strings.size}" }
    s << "\t.section .data.rel.ro,\"aw\",@progbits\n\t.balign 8\n.Limages:\n"
    images.each_index { |i| s << "\t.quad .Limage#{i}\n" }
    base = 0
    parts.each do |files, table|
      table.each do |u, kernels, vars|
        sym = "__nfcxx_cuda_lto_#{u.id}"
        { "kernels" => kernels, "vars" => vars }.each do |what, list|
          s << ".L#{what}_#{u.id}:\n"
          list.each { |entry, name, at| s << "\t.quad #{str.(entry)}, #{str.(name)}, #{base + at}\n" }
        end
        s << "\t.globl #{sym}\n\t.hidden #{sym}\n\t.type #{sym}, @object\n#{sym}:\n"
        s << "\t.quad .Limages, .Llibraries, .Lkernels_#{u.id}, #{kernels.size}, .Lvars_#{u.id}, #{vars.size}\n\t.size #{sym}, 48\n"
      end
      base += files.size
    end
    s << "\t.section .rodata.str1.1,\"aMS\",@progbits,1\n"
    strings.each { |t, l| s << "#{l}:\n\t.string \"#{t}\"\n" }
    s << "\t.section #{DONE},\"e\",@progbits\n\t.byte 1\n"
    s << "\t.section .note.GNU-stack,\"\",@progbits\n"
  end

  # The objects to add to the link CMD (none, or one), or nil when units have no device code for a reason said on standard error
  def objects(cmd, dir, dlink: false)
    return [] if ENV["NFCXX_LTO_DEVICE"] == "0"   # (this step's own look at the link, PathbLto.trace_link)
    return [] if !dlink && (PathbLto.mingw?(cmd) || PathbLto.csky?(cmd)) || cmd.any? { |a| %w[-r -c -S -E].include?(a) || a == "-Wl,-r" }
    dir = File.join(dir, "cuda")
    FileUtils.mkdir_p(dir)
    units = collect(cmd, dir, dlink: dlink)
    return [] if units.none?(&:wants?) && !dlink

    groups = units.group_by(&:settings).values.flat_map { |us| components(us) }
    jobs = [(ENV["NFCXX_NPROC"] || Etc.nprocessors).to_i, 1].max
    side = [groups.size, 4, jobs].min
    inner = [[jobs / side, 1].max, 16].min
    parts = Array.new(groups.size)
    errors = Array.new(groups.size)
    queue = groups.each_index.to_a
    side.times.map do
      Thread.new do
        while (g = queue.shift)
          begin
            parts[g] = compile(groups[g], File.join(dir, "m#{g}"), inner)
          rescue Failed => e
            errors[g] = e.message
          end
        end
      end
    end.each(&:join)
    raise Failed, errors.compact.join("\nnfcxx: -flto: ") if errors.any?

    asm = File.join(dir, "images.s")
    File.write(asm, assembly(parts))
    obj = File.join(dir, "images.o")
    raise Failed, "the object of the device images could not be made" unless system("as", "--64", "-o", obj, asm)
    [obj]
  rescue Failed => e
    warn("nfcxx: -flto: #{e.message}")
    nil
  end

  # CMD with those objects (before its first input), or nil
  def add(cmd, dir)
    objs = objects(cmd, dir)
    return objs && cmd if objs.nil? || objs.empty?
    at = PathbLto.input_indices(cmd).first
    [*cmd[0...at], *objs, *cmd[at..]]
  end

  # nvcc's device link (--dlink): the object alone. --link-args FILE DIR CMD...: add(CMD, DIR) for scripts/gcc-cc.rb, written
  # to FILE with a NUL after each word.
  def main(argv)
    if argv.first == "--link-args" && argv.size > 3
      cmd = add(argv.drop(3), argv[2]) or return 1
      File.binwrite(argv[1], cmd.map { |a| "#{a}\0" }.join)
      return 0
    end
    unless argv.first == "--dlink" && (at = argv.index("-o")) && argv[at + 1]
      warn("usage: pathb-lto-cuda.rb --dlink -o OUT.o FILE.o|LIB.a|-lNAME|-LDIR...")
      return 2
    end
    out = argv[at + 1]
    require "tmpdir"
    Dir.mktmpdir("nfcxx-dlink") do |dir|
      objs = objects(["cc", *argv[1...at], *argv[(at + 2)..]], dir, dlink: true) or return 1
      if objs.empty?
        warn("nfcxx: -dlink: one of the inputs is a device link's output already")
        return 1
      end
      FileUtils.cp(objs[0], out)
    end
    0
  end
end

exit(PathbLtoCuda.main(ARGV)) if $PROGRAM_NAME == __FILE__
