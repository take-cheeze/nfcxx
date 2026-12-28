#!/usr/bin/env ruby
# Path B: the C of scripts/pathb-c-emit.rb as many files instead of one, written (and compiled) in parallel. For a program
# whose C is too large for an optimizing compiler to take whole (docs/notes/mrbbc-pathb.md, "Splitting the C").
#
#   scripts/pathb-c-split.rb [--jobs=N] [--chunk-bytes=N] [--cc="CC FLAGS"] [--big-bytes=N] [--big-cc="CC FLAGS"] [--resume] FILE.ir DIR
#
# DIR (made if missing; it must be empty) gets cNNNN.c, each holding a run of functions of about --chunk-bytes of IR (2 MB)
# and the declarations they need, and data.c, which defines the cells and tables that the files share (dataNNNN.c, of about four
# times --chunk-bytes each, when they are more). A function of
# --big-bytes of IR or more (1 MB) has a file of its own, bigNNNN.c: an optimizer's time and memory grow faster than its size.
# With --cc each file is compiled by that command (`-c FILE.c -o FILE.o` added), a bigNNNN.c by --big-cc when given, --jobs
# at a time (the number of processors; fewer while the functions being written would need more memory than the machine has free,
# at about 90 bytes for a byte of IR); DIR/objects.txt lists the objects, a response file for the link. --resume keeps the
# objects that a run of the same IR and options left in DIR when it stopped, and does the rest.
#
# A file is named after its first function or definition, and where it ends depends on the function there alone (stable_runs):
# after a change to the program, the files of the parts that did not change are the same text under the same name, so a
# compiler cache (--cc="ccache cc ...", with the same DIR) compiles only the others.
#
# The files are the --stream C: the same function bodies. What is static there and used across files is a hidden symbol here:
#   cells (the inline caches) and tables  defined once, in data.c or dataNNNN.c
#   strings                               a literal in each file that uses one (the linker merges equal ones)
#
# Exit status: as pathb-c-emit.rb's (3: refused, 1: an error or a failed compile).
require "etc"
require "fileutils"
require "shellwords"
require "zlib"

# pathb-c-emit.rb's definitions, without the two lines that run it
emitter = File.join(__dir__, "pathb-c-emit.rb")
emitter_tail = "rc = main(ARGV)\nexit(rc) if rc != 0\n"
emitter_source = File.read(emitter, encoding: "UTF-8")
abort "error: #{emitter} no longer ends with its tail" unless emitter_source.end_with?(emitter_tail)
eval(emitter_source.delete_suffix(emitter_tail), TOPLEVEL_BINDING, emitter)

# [first, count] of each run of items, [name, bytes] pairs, of about target bytes: a run ends after an item whose name's hash
# falls within its share of target (so runs average it), but no run under a quarter of it ends, and none passes three times it.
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

class CSplit < CEmit
  HIDDEN = '__attribute__((visibility("hidden")))'.freeze

  # forms: the top-level forms but the functions; signatures: the functions' headers. Neither is kept.
  def initialize(forms, signatures, shims: false, modfn: false)
    super()
    self.stream_shims = shims
    self.stream_modfn = modfn
    module_head(forms + signatures) { nil }
    @tails = {}
    @aliases = []
    module_data(forms.reject { |f| f[0] == "data" || f[0] == "global" }, [], [])
    @head = @out.join("\n")
    @macros = {}   # C name => its #define
    @externs = {}  # C name => its declaration
    @defs = []     # data.c's definitions, in the IR's order
    forms.each { |f| add_item(f) if f[0] == "data" || f[0] == "global" }
    @fn_names = @fns.to_h { |name, _| [name, prototype(name) + ";"] }
  end

  # One file: bodies (the functions' C) after what they name.
  def file(bodies)
    names = {}
    bodies.each { |b| b.scan(/\b(?:[dg]_\w+|[A-Za-z_]\w*(?=\())|(?<=&)[A-Za-z_]\w*/) { |n| names[n] = true } }
    # (a function whose address is passed is named without a call)
    bodies.each { |b| b.scan(/\b(?:mrb|nfcx)\w*/) { |n| names[n] = true } }
    used = names.keys
    [@head, *used.filter_map { |n| @macros[n] }, *used.filter_map { |n| @externs[n] }, *used.filter_map { |n| @fn_names[n] }, "",
     *bodies].join("\n") + "\n"
  end

  # The definitions as runs of about size bytes, one file each: [first, count, name]. One run at least.
  def data_runs(size)
    names = @defs.map { |d| d[/\A[^=;]*?(\w+)(?=(?:\[\d+\])*(?: __attribute__\(\(used\)\))?\s*[=;])/, 1] || d[0, 64] }
    stable_runs(names.zip(@defs.map(&:bytesize)), size).map { |first, count| [first, count, names[first]] }
  end

  # The file of the definitions first...first + count, after what they name (each its own extern declaration, which has its type).
  def data_file(first, count)
    text = @defs[first, count].join("\n")
    used = {}
    text.scan(/\b[dg]_\w+/) { |n| used[n] = true }
    [@head, *used.keys.filter_map { |n| @macros[n] }, *used.keys.filter_map { |n| @externs[n] }, "", text].join("\n") + "\n"
  end

  private

  def add_item(f)
    text = f[0] == "data" ? emit_data(f) : emit_global(f)
    if text.start_with?("#define ")
      @macros[text[/\A#define (\w+)/, 1]] = text
      return
    end
    # `static TYPE NAME...;` or `static TYPE NAME... = INIT;`, a record's after its struct and size check
    at = text.rindex(/^static /) or raise Refused, "#{f[1]}: no static definition"
    types = text[0, at]
    decl = text[at + 7, text.length]
    head = decl.include?(" = ") ? decl[0, decl.index(" = ")] : decl.chomp(";")
    name = head[/(\w+)(?:\[\d+\])*(?: __attribute__\(\(used\)\))?\z/, 1] or raise Refused, "#{f[1]}: no name in #{head}"
    # (a cell's type is a union of its own in each file; the size and the alignment are the same)
    @externs[name] = "#{types}extern #{HIDDEN} #{head.sub(" __attribute__((used))", "")};"
    # (data.c has the extern declaration, whose anonymous union would be another type than the definition's)
    if decl.start_with?("union ")
      tag = "union #{name}_u"
      @externs[name] = @externs[name].sub("union ", tag + " ")
      decl = decl.sub(/\Aunion \{.*\}/, tag)
    end
    @defs << decl
  end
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

def split_main(argv)
  opts = { "jobs" => Etc.nprocessors.to_s, "chunk-bytes" => "2000000", "big-bytes" => "1000000", "cc" => nil, "big-cc" => nil }
  argv = argv.reject do |a|
    m = a.match(/\A--([a-z-]+)=(.*)\z/m)
    next false unless m && opts.key?(m[1])
    opts[m[1]] = m[2]
    true
  end
  resume = !argv.delete("--resume").nil?
  if argv.length != 2 || argv.any? { |a| a.start_with?("--") }
    warn "usage: pathb-c-split.rb [--jobs=N] [--chunk-bytes=N] [--cc=CMD] [--big-bytes=N] [--big-cc=CMD] [--resume] FILE.ir DIR"
    return 1
  end
  path, dir = argv
  FileUtils.mkdir_p(dir)
  unless resume || Dir.empty?(dir)
    warn "error: #{dir} is not empty"
    return 1
  end
  forms = []
  signatures = []
  fns = []
  File.open(path, "rb") do |file|
    top_ranges(path).each do |at, length, line|
      if line.start_with?("(function ")
        signatures << parse_forms(tokenize(line.chomp + ")"))[0]
        fns << [at, length, signatures.last[1].to_s]
      else
        file.seek(at)
        parse_forms(tokenize(file.read(length))).each { |f| forms << f }
      end
    end
  end
  raise BadIR, "the input is not an (ir-module ...) IR text" if forms.empty?
  text = File.binread(path) if File.size(path) < 1 << 20
  emit = CSplit.new(forms, signatures, shims: text ? text.include?("nfcx_shim_") : grep?(path, "nfcx_shim_"),
                                       modfn: text ? text.include?("nfcx_modfn_") : grep?(path, "nfcx_modfn_"))
  text = forms = signatures = nil

  # the files, the ones that take longest first: [name, functions]
  big, rest = fns.partition { |_, length, _| length >= opts["big-bytes"].to_i }
  files = big.sort_by { |_, length, _| -length }.map { |f| ["big_#{f[2]}", [f]] }
  data = emit.data_runs(4 * opts["chunk-bytes"].to_i)
  data.each { |first, count, name| files << [data.length == 1 ? "data" : "data_#{name}", [:data, first, count]] }
  stable_runs(rest.map { |_, length, name| [name, length] }, opts["chunk-bytes"].to_i).each do |first, count|
    files << ["c_#{rest[first][2]}", rest[first, count]] if count.positive?
  end

  # (the tables stay shared with the workers' processes)
  Process.respond_to?(:warmup) ? Process.warmup : GC.start
  running = {}
  budget = free_memory * 8 / 10 / BYTES_PER_IR
  weight = files.to_h { |name, run| [name, run[0] == :data ? 0 : run.sum { |_, length, _| length }] }
  failed = nil
  queue = files.reject { |name, _| resume && opts["cc"] && File.exist?(File.join(dir, "#{name}.o")) }
  until (queue.empty? || failed) && running.empty?
    while !failed && !queue.empty? && running.length < [opts["jobs"].to_i, 1].max
      used = running.sum { |_, n| weight[n] }
      at = running.empty? ? 0 : queue.index { |n, _| used + weight[n] <= budget }
      break if at.nil?
      name, run = queue.delete_at(at)
      begin
        pid = fork do
          exit!(split_file(emit, path, File.join(dir, name), run, (name.start_with?("big") && opts["big-cc"]) || opts["cc"]))
        end
      rescue SystemCallError => e
        # (fewer processes than asked for: the file waits for one of those running to end)
        if running.empty?
          warn "error: cannot start a process for #{name}.c: #{e.message}"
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
    warn "error: #{name}.c failed" unless status.success?
  end
  return failed if failed
  File.write(File.join(dir, "objects.txt"), files.map { |name, _| File.join(dir, name) + ".o\n" }.join) if opts["cc"]
  0
end

BYTES_PER_IR = 90

# the bytes that new processes can have (Linux's MemAvailable; elsewhere no limit)
def free_memory
  File.read("/proc/meminfo")[/^MemAvailable:\s*(\d+)/, 1].to_i * 1024
rescue SystemCallError
  1 << 62
end

def grep?(path, word)
  File.foreach(path, mode: "rb") { |line| return true if line.include?(word) }
  false
end

# Writes one file and compiles it; the exit status.
def split_file(emit, path, base, run, cc)
  if run[0] == :data
    File.binwrite(base + ".c", emit.data_file(run[1], run[2]))
  else
    bodies = File.open(path, "rb") do |file|
      run.flat_map do |at, length, _|
        file.seek(at)
        parse_forms(tokenize(file.read(length))).map { |f| emit.emit_function(f) }
      end
    end
    File.binwrite(base + ".c", emit.file(bodies))
  end
  return 0 if cc.nil?
  # (the object appears whole, or a --resume would keep a half of one)
  return 1 unless system("#{cc} -c #{Shellwords.escape(base)}.c -o #{Shellwords.escape(base)}.part.o")
  File.rename("#{base}.part.o", "#{base}.o")
  0
rescue Refused => e
  warn "refused: #{e.message}"
  3
rescue BadIR => e
  warn "error: #{e.message}"
  1
end

begin
  rc = split_main(ARGV)
rescue Refused => e
  warn "refused: #{e.message}"
  rc = 3
rescue BadIR => e
  warn "error: #{e.message}"
  rc = 1
end
exit(rc)
