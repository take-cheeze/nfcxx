#!/usr/bin/env ruby
# How many weak (inline and template instantiation) functions the objects of a multi-file C++ build emit, how many are
# distinct, and what the duplicates cost (docs/notes/shared-instantiation.md). Needs readelf and c++filt (ELF); measure
# needs strace and the built front end.
#
#   ruby scripts/shared-instantiation.rb count OBJ...
#   ruby scripts/shared-instantiation.rb measure --backend=gcc|pathb --out=DIR [--claimed=drop]
#       [--flags="-I... -std=c++20"] SRC...
#
# measure compiles each SRC by the stages of the driver and times them (CPU seconds, children included): the front end,
# the back end, and the back end again without the weak functions an earlier SRC already emitted, which is what a
# cross-file claim table would leave to do. gcc: the body stays for inlining, as `extern inline` with gnu_inline, and
# no out-of-line copy is made; with --claimed=drop it becomes a declaration. Path B: the function is inlined and then
# dropped, as thin LTO's imported copies are (PATHB_DROP_LIST); with --claimed=drop it is removed from the IR first.
# A body that is gone is not inlined either, so drop bounds the saving from above.
require "fileutils"
require "open3"
require "shellwords"

ROOT = File.expand_path("..", __dir__)

Body = Struct.new(:name, :size)

# the weak function bodies an object defines (aliases, such as C1 and C2 constructors, are one body), and the size of
# all its function bodies
def bodies(obj)
  out, st = Open3.capture2("readelf", "-sW", obj)
  abort "readelf #{obj} failed" unless st.success?
  weak = {}
  all = {}
  out.each_line do |l|
    f = l.split
    next unless f.size == 8 && f[3] == "FUNC" && f[6] != "UND"
    key = [f[6], f[1]]
    size = Integer(f[2])
    all[key] = [all[key].to_i, size].max
    next unless f[4] == "WEAK"
    b = (weak[key] ||= Body.new(f[7], size))
    b.name = f[7] if f[7] < b.name
    b.size = [b.size, size].max
  end
  [weak.values, all.values.sum]
end

def template?(demangled) = demangled.include?("<")

def count(objs)
  emitted = []
  text = 0
  objs.each do |o|
    w, t = bodies(o)
    emitted.concat(w)
    text += t
  end
  by = emitted.group_by(&:name)
  names = by.keys
  dem = names.empty? ? [] : Open3.capture2("c++filt", stdin_data: names.join("\n")).first.lines(chomp: true)
  tmpl = names.zip(dem).to_h { |n, d| [n, template?(d)] }
  row = lambda do |label, keys|
    e = keys.sum { |k| by[k].size }
    bytes = keys.sum { |k| by[k].sum(&:size) }
    one = keys.sum { |k| by[k].first.size }
    printf "%-22s emitted %6d  distinct %6d  duplicate %5.1f%%  bytes %9d  duplicate bytes %9d\n", label, e, keys.size,
           e.zero? ? 0 : 100.0 * (e - keys.size) / e, bytes, bytes - one
    bytes - one
  end
  puts "objects #{objs.size}, all function bytes #{text}"
  row.call("template", names.select { |n| tmpl[n] })
  row.call("other inline", names.reject { |n| tmpl[n] })
  dup = row.call("all weak functions", names)
  printf "duplicate bytes are %.1f%% of all function bytes\n", 100.0 * dup / [text, 1].max
end

# CPU seconds (user + system) of a command and everything it waits for
def cpu(env, *cmd, out: nil)
  t0 = Process.times
  opts = out ? { out: out } : {}
  ok = system(env, *cmd, **opts)
  t1 = Process.times
  [ok, t1.cutime + t1.cstime - t0.cutime - t0.cstime]
end

# the argument vector of the first program named NAME that the driver runs
def argv_of(trace, name)
  File.foreach(trace) do |l|
    next unless l =~ /execve\("[^"]*\/#{Regexp.escape(name)}", \[(.*?)\], (?:0x|\[).*= 0$/
    return $1.scan(/"((?:[^"\\]|\\.)*)"/).map { |m| m[0].gsub(/\\(.)/) { $1 } }
  end
  nil
end

def gcc_stages(src, flags, dir, base)
  trace = "#{dir}/#{base}.strace"
  quiet = { out: File::NULL, err: File::NULL }
  system("strace", "-f", "-s", "100000", "-e", "trace=execve", "-o", trace,
         "#{ROOT}/nfcxx", "--backend=gcc", *flags, "-c", src, "-o", "#{dir}/#{base}.driver.o", **quiet) or return nil
  fe = argv_of(trace, "cpfe")
  be = argv_of(trace, "gcc-cc.rb")
  return nil unless fe && be
  c = "#{dir}/#{base}.int.c"
  fe.map! { |a| a.start_with?("--gen_c_file_name=") ? "--gen_c_file_name=#{c}" : a }
  be.map! { |a| a.end_with?(".int.c") ? c : a }
  [fe, be, c]
end

# C tokens that can hide a brace or a parenthesis, then the brackets
C_TOKEN = %r{"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'|/\*.*?\*/|^\#[^\n]*|[(){}]}m

# the index after the bracket that closes the one opened first at or after from
def closing(text, from, open, shut)
  depth = 0
  while (m = C_TOKEN.match(text, from))
    from = m.end(0)
    depth += 1 if m[0] == open
    return from if m[0] == shut && (depth -= 1).zero?
  end
  nil
end

# the generated C with the claimed definitions turned into declarations
def drop_bodies(text, claimed)
  cut = 0
  spans = []
  at = 0
  while (m = %r{__attribute__\(\(__weak__\)\) /\* COMDAT group: \w+ \*/[^;\{\}]*?\b(_Z\w+)\(}.match(text, at))
    at = m.end(0)
    next unless claimed[m[1]] && (params = closing(text, at - 1, "(", ")"))
    brace = /\G(?:\s|^\#[^\n]*)*\{/m.match(text, params) or next
    done = closing(text, brace.end(0) - 1, "{", "}") or next
    spans << [brace.end(0) - 1, done]
    at = done
    cut += 1
  end
  spans.reverse_each { |a, b| text[a...b] = ";" }
  [text, cut]
end

def measure(backend, dir, flags, drop, srcs)
  FileUtils.mkdir_p(dir)
  ENV["EDG_BASE"] ||= "#{ROOT}/build/edg-base" if backend == "gcc" # as the driver sets it for cpfe
  claimed = {}
  total = { fe: 0.0, be: 0.0, claimed_be: 0.0 }
  objs = []
  srcs.each_with_index do |src, i|
    src = File.expand_path(src)
    base = "#{i}-#{File.basename(src, ".*")}"
    obj = "#{dir}/#{base}.o"
    if backend == "gcc"
      fe, be, input = gcc_stages(src, flags, dir, base)
      next warn("#{src}: the driver failed, skipped") unless fe
      fe_ok, fe_t = cpu({}, *fe, out: File::NULL)
      be_at = be.index("-o") + 1
      be[be_at] = obj
      be_ok, be_t = cpu({}, *be)
    else
      input = "#{dir}/#{base}.ir"
      fe_ok, fe_t = cpu({}, "#{ROOT}/scripts/pathb-dump.rb", "--ir", "--ir-noinline", "--ir-fresh", *flags, src, out: input)
      next warn("#{src}: the front end failed, skipped") unless fe_ok
      be = ["#{ROOT}/scripts/pathb-cc.rb", *flags, src, "-o", obj]
      be_ok, be_t = cpu({ "PATHB_IR" => input, "PATHB_IR_PASSES" => "1" }, *be)
    end
    next warn("#{src}: compile failed, skipped") unless fe_ok && be_ok

    # again, without what an earlier file emitted
    text = File.binread(input)
    names = nil
    cut = 0
    if backend == "gcc" && drop
      text, cut = drop_bodies(text, claimed)
    elsif backend == "pathb" && !drop
      names = "#{dir}/#{base}.claimed.names"
      File.write(names, claimed.keys.map { |n| "#{n}\n" }.join)
      cut = claimed.size
    elsif backend == "gcc"
      text.gsub!(%r{(?:\b(?:extern|__inline__)\s+(?:\#[^\n]*\n\s*)*)*__attribute__\(\(__weak__\)\) /\* COMDAT group: \w+ \*/([^;\{\}]*?)\b(_Z\w+)\(}) do
        whole, pre, name = $~[0], $1, $2
        next whole unless claimed[name]
        cut += 1
        "extern __inline__ __attribute__((__gnu_inline__)) #{pre.gsub(/\b(extern|__inline__|inline)\b/, "")}#{name}("
      end
    else
      # the IR is one s-expression per form, each starting in the first column
      text = text.split(/^(?=\()/).reject do |form|
        name = form[/\A\(function "([^"]+)"/, 1]
        name && claimed[name] && form.include?("(weak)") && (cut += 1)
      end.join
    end
    again = input.sub(/(\.int)?\.(c|ir)\z/, '.claimed\0')
    File.binwrite(again, text)
    cobj = "#{dir}/#{base}.claimed.o"
    if backend == "gcc"
      be2 = be.map { |a| a == input ? again : a }
      be2[be.index("-o") + 1] = cobj
      ok, t = cpu({}, *be2)
    else
      env = { "PATHB_IR" => again, "PATHB_IR_PASSES" => "1" }
      env["PATHB_DROP_LIST"] = names if names
      ok, t = cpu(env, "#{ROOT}/scripts/pathb-cc.rb", *flags, src, "-o", cobj)
    end
    next warn("#{src}: compile without the claimed functions failed, skipped") unless ok

    bodies(cobj)[0].each { |b| claimed[b.name] = true } # what that compile did emit
    objs << obj
    total[:fe] += fe_t
    total[:be] += be_t
    total[:claimed_be] += t
    printf "%-36s front %6.2f  back %6.2f  back claimed %6.2f  (%d cut)\n", base, fe_t, be_t, t, cut
    $stdout.flush
  end
  fe, be, c = total.values_at(:fe, :be, :claimed_be)
  printf "TOTAL files %d  front %.1f  back %.1f  back with claim table %.1f  saved %.1f = %.1f%% of back, %.1f%% of front+back\n",
         objs.size, fe, be, c, be - c, 100 * (be - c) / [be, 0.001].max, 100 * (be - c) / [fe + be, 0.001].max
  count(objs)
end

cmd = ARGV.shift
case cmd
when "count" then count(ARGV)
when "measure"
  opts = {}
  opts[$1] = $2 while ARGV.first =~ /\A--(backend|out|flags|claimed)=(.*)\z/m && ARGV.shift
  measure(opts.fetch("backend"), File.expand_path(opts.fetch("out")), Shellwords.split(opts.fetch("flags", "")),
          opts.fetch("claimed", "inline") == "drop", ARGV)
else abort "usage: shared-instantiation.rb count OBJ... | measure --backend=gcc|pathb --out=DIR [--flags=...] SRC..."
end
