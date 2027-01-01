#!/usr/bin/env ruby
# Path B: the IL of scripts/pathb-qbe-emit.rb as many files instead of one, written, compiled and assembled in parallel. For a
# program whose IL is too large for one run of the code generator (a closed world's is gigabytes: docs/notes/mrbbc-pathb.md,
# "Splitting the IL").
#
#   scripts/pathb-qbe-split.rb [--jobs=N] [--chunk-bytes=N] [--big-bytes=N] [--cg=CMD] [--cg-flags=FLAGS] [--as="CC FLAGS"]
#                              [--keep] [--byte-strings] [--inline-copies] [--no-dispatch-tables] FILE.ir DIR
#
# DIR (made if missing; it must be empty) gets c_NAME.ssa, each holding a run of functions of about --chunk-bytes of IR (8 MB),
# and data.ssa, which defines the module's data (data_NAME.ssa, of about four times --chunk-bytes each, when they are more).
# A function of --big-bytes of IR or more (4 MB) has a file of its own, big_NAME.ssa. With --cg each file is compiled to an
# object by that command (scripts/mrbbc-codegen is tools/pathb-cg, whose own assembler writes the object: `-c -o FILE.o
# FILE.ssa` added, no C compiler and no assembler run), --jobs at a time (the number of processors; fewer while the functions
# being written would need more memory than the machine has free); the .ssa is removed then unless --keep, and
# DIR/objects.txt lists the objects, a response file for the link. --as="CC FLAGS" assembles with that command instead (`-o
# FILE.s FILE.ssa` and `-c FILE.s -o FILE.o` added). --cg-flags are the code generator's options, by default those for a small
# program, `-U -z -f -B`: no unwind tables (the code of mrbbc unwinds by the status its calls return), next to no padding
# between functions, a section for each function (the linker's --gc-sections), no endbr64.
#
# A file is named after its first function or definition, and where it ends depends on the function there alone
# (stable_runs): after a change to the program, the files of the parts that did not change are the same text under the same
# name.
#
# The files are the --stream IL: the same function bodies. What is local there and used across files is exported here:
#   the module's data and its functions   defined once, with `export`
#   what a function's code adds           a file's own copy: the cells of extern addresses, the helpers of volatile
#                                         accesses, the startup tables, the escape sink
# String data is `b "..."` items (the emitter's --string-data: the same bytes, a fraction of the text) unless --byte-strings.
# mrbbc's two dispatchers are tables of functions (the emitter's --dispatch-tables) unless --no-dispatch-tables.
# What needs the driver's work on the assembly (weak references, aliases, raw assembly, x87 thunks) is refused.
#
# Exit status: as pathb-qbe-emit.rb's (3: refused, 1: an error or a failed compile).
require "etc"
require "fileutils"
require "shellwords"
require "zlib"

# pathb-qbe-emit.rb's definitions, without the two lines that run it
emitter = File.join(__dir__, "pathb-qbe-emit.rb")
emitter_tail = "rc = main(ARGV)\nexit(rc) if rc != 0\n"
emitter_source = File.read(emitter, encoding: "UTF-8")
abort "error: #{emitter} no longer ends with its tail" unless emitter_source.end_with?(emitter_tail)
eval(emitter_source.delete_suffix(emitter_tail), TOPLEVEL_BINDING, emitter)

# [first, count] of each run of items, [name, bytes] pairs, of about target bytes: a run ends
# after an item whose name's hash falls within its share of target, but no run under a quarter of it ends, and none passes
# three times it.
def stable_runs(items, target)
  runs = [[0, 0]]
  bytes = 0
  items.each_with_index do |(name, size), i|
    runs << [i, 0] and bytes = 0 if runs.last[1].positive? && (bytes >= 3 * target || bytes + size > 3 * target)
    runs.last[1] += 1
    bytes += size
    next unless bytes >= target / 4 && i + 1 < items.length && Zlib.crc32(name) * target < size << 32
    runs << [i + 1, 0]
    bytes = 0
  end
  runs
end

# The byte ranges of the top-level forms: [offset, length, first line].
def top_ranges(path)
  ranges = []
  File.open(path, "rb") do |file|
    at = 0
    file.each_line do |line|
      ranges << [at, 0, line] if line.start_with?("(") || ranges.empty?
      ranges.last[1] += line.bytesize
      at += line.bytesize
    end
  end
  ranges
end

# the bytes that new processes can have (Linux's MemAvailable; elsewhere no limit)
def free_memory
  File.read("/proc/meminfo")[/^MemAvailable:\s*(\d+)/, 1].to_i * 1024
rescue SystemCallError
  1 << 62
end

# a worker's memory for a byte of IR that it emits
QBE_SPLIT_BYTES_PER_IR = 60

SPLIT_MARKS = [WEAK_MARK, ALIAS_MARK, RAW_ASM_MARK, ASM_MARK, X87_MARK].freeze

# line, which no mark of the driver's work on the assembly starts
def split_plain(line)
  mark = SPLIT_MARKS.find { |m| line.start_with?(m) }
  raise Refused, "split IL with `#{line[0, 60]}`: it needs the driver's work on the assembly" if mark
  line
end

# A definition of the module's data, exported: [thread ][export ][section "S" "F" ]data $NAME = ...
def split_export_data(line)
  m = line.match(/\A(thread )?(export )?(?=(?:section "[^"]*" "[^"]*" )?data \$)/)
  return split_plain(line) if m.nil? || m[2]
  "#{m[1]}export #{m.post_match}"
end

class QbeSplit
  attr_reader :fns

  # path's module: the forms but the functions are emitted (the data), of the functions the places are kept
  def initialize(path)
    forms = []
    @fns = [] # [offset, length, name]
    @path = path
    File.open(path, "rb") do |file|
      top_ranges(path).each do |at, length, line|
        if line.start_with?("(function ")
          name_at = line.index("\"")
          raise BadIR, "function form without a name" unless name_at
          name, = read_string(line, name_at)
          @fns << [at, length, IRStr.new(name).to_s]
        else
          file.seek(at)
          stream_form(file.read(length)).each { |f| forms << f }
        end
      end
    end
    raise BadIR, "the input is not an (ir-module ...) IR text" if forms.empty? || head_of(forms[0]) != "ir-module"
    check_layout(forms[0])
    semantic_layouts = BorrowLayouts.new(forms, BadIR, Refused)
    BorrowCallEffects.new(forms, semantic_layouts, BadIR, Refused)
    raise Refused, "split IL with x87 thunks" if forms.any? { |f| head_of(f) == "x87-thunk" }
    forms.each do |f|
      h = head_of(f)
      raise Refused, "split IL with a top-level (#{h} ...): it needs the driver's work on the assembly" if %w[asm-decl alias].include?(h)
    end
    @mod = Module_.new
    weak = weak_refs(forms)
    @fns.each { |_, _, n| weak.delete(n) }
    raise Refused, "split IL with weak references (#{weak.keys.first}): they need the driver's work on the assembly" unless weak.empty?
    forms.drop(1).each { |f| declare_abi_type(@mod, f) if head_of(f) == "abi-type" }
    @fns.each { |_, _, n| @mod.funcs[n] = true }
    emit_module_head(@mod, forms)
    @types, defs = @mod.out.partition { |l| l.start_with?("type ") }
    @mod.out = []
    @defs = defs.map { |l| split_export_data(l) }
  end

  # The definitions as runs of about size bytes, one file each: [first, count, name]. One run at least.
  def data_runs(size)
    names = @defs.map { |d| d[/data \$(\S+)/, 1] || d[0, 64] }
    stable_runs(names.zip(@defs.map(&:bytesize)), size).map { |first, count| [first, count, names[first]] }
  end

  # The file of the definitions first...first + count.
  def data_file(first, count)
    [QBE_HEADER.chomp, *@types, *@defs[first, count]].join("\n") + "\n"
  end

  # The file of the functions of run ([offset, length, name] each), written to out: each one's lines as it is emitted, then
  # what their code added to the module (emit_module_tail), which stays local to the file.
  def functions_file(run, out)
    out.write([QBE_HEADER.chomp, *@types].join("\n") + "\n")
    File.open(@path, "rb") do |file|
      run.each do |at, length, name|
        file.seek(at)
        stream_form(file.read(length)).each { |f| emit_top_form(@mod, f) }
        head = /\Afunction (?:\S+ )?\$#{Regexp.escape(qsym(name))}\(/
        lines = @mod.out.map { |l| head.match?(l) ? "export #{l}" : split_plain(l) }
        out.write(lines.join("\n") + "\n") unless lines.empty?
        @mod.out = []
      end
    end
    emit_module_tail(@mod, [])
    out.write(@mod.out.map { |l| split_plain(l) }.join("\n") + "\n") unless @mod.out.empty?
    @mod.out = []
  end
end

# Writes one file, compiles and assembles it; the exit status.
def qbe_split_file(emit, base, run, opts)
  File.open(base + ".ssa", "wb") do |out|
    run[0] == :data ? out.write(emit.data_file(run[1], run[2])) : emit.functions_file(run, out)
  end
  return 0 if opts["cg"].nil?
  quoted = Shellwords.escape(base)
  # (the object appears whole)
  if opts["as"].empty?
    return 1 unless system("#{opts["cg"]} #{opts["cg-flags"]} -c -o #{quoted}.part.o #{quoted}.ssa")
  else
    return 1 unless system("#{opts["cg"]} #{opts["cg-flags"]} -o #{quoted}.s #{quoted}.ssa")
    return 1 unless system("#{opts["as"]} -c #{quoted}.s -o #{quoted}.part.o")
    File.delete(base + ".s") unless opts["keep"]
  end
  File.rename("#{base}.part.o", "#{base}.o")
  File.delete(base + ".ssa") unless opts["keep"]
  0
rescue Refused => e
  warn "refused: #{e.message}"
  3
rescue BadIR => e
  warn "error: #{e.message}"
  1
end

def qbe_split_main(argv)
  opts = { "jobs" => Etc.nprocessors.to_s, "chunk-bytes" => "8000000", "big-bytes" => "4000000", "cg" => nil, "cg-flags" => "-U -z -f -B",
           "as" => "" }
  argv = argv.reject do |a|
    m = a.match(/\A--([a-z-]+)=(.*)\z/m)
    next false unless m && opts.key?(m[1])
    opts[m[1]] = m[2]
    true
  end
  opts["keep"] = !argv.delete("--keep").nil?
  $string_data = argv.delete("--byte-strings").nil?
  $inline_copies = true unless argv.delete("--inline-copies").nil?
  $dispatch_tables = argv.delete("--no-dispatch-tables").nil?
  if argv.length != 2 || argv.any? { |a| a.start_with?("--") }
    warn "usage: pathb-qbe-split.rb [--jobs=N] [--chunk-bytes=N] [--big-bytes=N] [--cg=CMD] [--cg-flags=FLAGS] [--as=CMD] [--keep] " \
         "[--byte-strings] [--inline-copies] [--no-dispatch-tables] FILE.ir DIR"
    return 1
  end
  path, dir = argv
  FileUtils.mkdir_p(dir)
  unless Dir.empty?(dir)
    warn "error: #{dir} is not empty"
    return 1
  end
  emit = QbeSplit.new(path)

  # the files, the ones that take longest first: [name, functions]
  big, rest = emit.fns.partition { |_, length, _| length >= opts["big-bytes"].to_i }
  files = big.sort_by { |_, length, _| -length }.map { |f| ["big_#{f[2]}", [f]] }
  data = emit.data_runs(4 * opts["chunk-bytes"].to_i)
  data.each { |first, count, name| files << [data.length == 1 ? "data" : "data_#{name}", [:data, first, count]] }
  stable_runs(rest.map { |_, length, name| [name, length] }, opts["chunk-bytes"].to_i).each do |first, count|
    files << ["c_#{rest[first][2]}", rest[first, count]] if count.positive?
  end
  # (the tables stay shared with the workers' processes)
  Process.respond_to?(:warmup) ? Process.warmup : GC.start
  running = {}
  budget = free_memory * 8 / 10 / QBE_SPLIT_BYTES_PER_IR
  weight = files.to_h { |name, run| [name, run[0] == :data ? 0 : run.sum { |_, length, _| length }] }
  failed = nil
  queue = files.dup
  until (queue.empty? || failed) && running.empty?
    while !failed && !queue.empty? && running.length < [opts["jobs"].to_i, 1].max
      used = running.sum { |_, n| weight[n] }
      at = running.empty? ? 0 : queue.index { |n, _| used + weight[n] <= budget }
      break if at.nil?
      name, run = queue.delete_at(at)
      begin
        pid = fork { exit!(qbe_split_file(emit, File.join(dir, name), run, opts)) }
      rescue SystemCallError => e
        # (fewer processes than asked for: the file waits for one of those running to end)
        if running.empty?
          warn "error: cannot start a process for #{name}.ssa: #{e.message}"
          return 1
        end
        queue.unshift([name, run])
        break
      end
      running[pid] = name
    end
    pid, status = Process.wait2
    name = running.delete(pid)
    failed ||= status.exitstatus || 1 unless status.success?
    warn "error: #{name}.ssa failed" unless status.success?
  end
  return failed if failed
  File.write(File.join(dir, "objects.txt"), files.map { |name, _| File.join(dir, name) + ".o\n" }.join) if opts["cg"]
  0
end

begin
  rc = qbe_split_main(ARGV)
rescue Refused => e
  warn "refused: #{e.message}"
  rc = 3
rescue BadIR => e
  warn "error: #{e.message}"
  rc = 1
end
exit(rc)
