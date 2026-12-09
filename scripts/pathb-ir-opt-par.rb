#!/usr/bin/env ruby
# frozen_string_literal: true

# pathb-ir-opt-par.rb: scripts/pathb-ir-opt.rb with its scalar replacement shared out among forked workers (CRuby). The
# functions of a module are independent: the workers take them heaviest first, each to the least loaded worker, and send
# their results back in Marshal form, so the output is the serial pass's, byte for byte. pathb-ir-opt.rb itself stays
# serial: the closed-world builds (bc2cpp, mrbbc) compile it, and they have no fork, pipes or Marshal.
#   ruby scripts/pathb-ir-opt-par.rb [pathb-ir-opt.rb's options] [FILE.ir | -]
# --jobs=N sets the workers (default NFCXX_IR_OPT_JOBS, or the processors up to 16); the pass is serial with --unroll-limit (a count across
# functions), for a single function, or when a worker fails. The CUDA driver runs this (scripts/nfcxx-cuda-device.rb).

require "etc"
require "rbconfig"

# The Ruby that runs the passes (the output does not depend on it). This script runs itself again, once, before it loads
# the passes:
# - with YJIT when a CRuby that has it is at hand (this one, PATHB_IR_OPT_RUBY, or the newest 3.3 or later in the Nix store);
# - with its string literals frozen (--enable=frozen-string-literal): pathb-ir-opt.rb compares atoms with literals such as
#   "let" in every walk, and a literal that is not frozen is a new String each time it is evaluated (three quarters of what
#   the scalar replacement allocated);
# - with a larger starting heap (IR_OPT_GC_ENV), which spares most of the collections of the workers (a worker's major
#   collection marks the whole module it shares with the parent).
# Together they take more than half off the passes' time (llama.cpp's mmq instances: 540 CPU-seconds to 190). A setting the
# environment already has is kept. PATHB_IR_OPT_JIT=0: no YJIT; PATHB_IR_OPT_FROZEN=0: literals as Ruby makes them;
# PATHB_IR_OPT_RELAUNCH=0: no second run.
IR_OPT_GC_ENV = { "RUBY_GC_HEAP_0_INIT_SLOTS" => "2000000", "RUBY_GC_HEAP_1_INIT_SLOTS" => "2000000",
                  "RUBY_GC_HEAP_2_INIT_SLOTS" => "500000" }.freeze
YJIT_PROBE = "exit(defined?(RubyVM::YJIT) && RubyVM::YJIT.enabled? ? 0 : 1)"

def yjit_ruby?(ruby)
  system(ruby, "--yjit", "-e", YJIT_PROBE, in: File::NULL, out: File::NULL, err: File::NULL) == true
rescue SystemCallError
  false
end

# [ruby, flags] for the second run
def ir_opt_ruby
  return [RbConfig.ruby, []] if ENV["PATHB_IR_OPT_JIT"] == "0"
  return [RbConfig.ruby, ["--yjit"]] if defined?(RubyVM::YJIT)

  mine = ENV["PATHB_IR_OPT_RUBY"].to_s
  return [mine, ["--yjit"]] if !mine.empty? && yjit_ruby?(mine)

  store = Dir.glob("/nix/store/*-ruby-[34].*/bin/ruby").filter_map do |r|
    v = r[%r{-ruby-(\d+(?:\.\d+)*)/bin/ruby\z}, 1] or next
    k = v.split(".").map(&:to_i)
    [k, r] if (k <=> [3, 3]) >= 0
  end
  store.sort.reverse_each { |_, r| return [r, ["--yjit"]] if yjit_ruby?(r) }
  [RbConfig.ruby, []]
end

if ENV["PATHB_IR_OPT_RELAUNCHED"].nil? && ENV["PATHB_IR_OPT_RELAUNCH"] != "0"
  env = { "PATHB_IR_OPT_RELAUNCHED" => "1" }
  IR_OPT_GC_ENV.each { |k, v| env[k] = v unless ENV[k] }
  ruby, flags = ir_opt_ruby
  frozen = ENV["PATHB_IR_OPT_FROZEN"] != "0"
  env["PATHB_IR_OPT_FROZEN"] = frozen ? "1" : "0"
  flags += ["--enable=frozen-string-literal"] if frozen
  begin
    exec(env, ruby, *flags, __FILE__, *ARGV)
  rescue SystemCallError
    # this Ruby goes on
  end
end

$pathb_ir_opt_lib = true
require_relative "pathb-ir-opt"

# pathb-ir-opt.rb's IdentityMap keys its entries by object_id, for the pinned mruby; CRuby has compare_by_identity, which
# spares the object ids (CRuby keeps a table of the objects it has given one).
class IdentityMap
  def initialize
    @h = {}.compare_by_identity
  end

  def [](k) = @h[k]

  def []=(k, v)
    @h[k] = v
  end

  def fetch(k, &blk) = @h.fetch(k, &blk)
end

# pathb-ir-opt.rb's tokenize with its atoms interned (String#-@, frozen and shared: the IR repeats a few thousand atoms
# millions of times) and one "(" and one ")": the parsed module is a fifth of the objects, which every major collection marks,
# the workers' included. The passes never change an atom in place (they build new ones).
TOK_OPEN = "("
TOK_CLOSE = ")"

def tokenize(text)
  toks = []
  i = 0
  n = text.bytesize
  while i < n
    c = text.getbyte(i)
    if c == 32 || c == 10 || c == 9 || c == 13
      i += 1
    elsif c == 40
      toks << TOK_OPEN
      i += 1
    elsif c == 41
      toks << TOK_CLOSE
      i += 1
    elsif c == 34 || ((c == 36 || c == 38) && text.getbyte(i + 1) == 34)   # " or $" or &"
      j = c == 34 ? i + 1 : i + 2
      while true
        raise BadIR, "unterminated string in IR" if j >= n
        break if text.getbyte(j) == 34
        j += text.getbyte(j) == 92 ? 2 : 1
      end
      toks << -text.byteslice(i, j + 1 - i)
      i = j + 1
    else
      j = i
      while j < n
        d = text.getbyte(j)
        break if d == 32 || d == 10 || d == 9 || d == 13 || d == 40 || d == 41
        j += 1
      end
      toks << -text.byteslice(i, j - i)
      i = j
    end
  end
  toks
end

def default_jobs
  n = ENV["NFCXX_IR_OPT_JOBS"].to_i
  n.positive? ? n : [Etc.nprocessors, 16].min
end

# fork_map(items, jobs) { |item| result }: the results of the block for items, in their order, computed by up to jobs forked
# workers, or nil when a worker fails. The items are dealt out as the workers ask for them, first come first served (put
# the heaviest first): the parent writes their positions to one pipe that every worker reads, four bytes a read (a read of a
# pipe is atomic, so no two workers take the same item), and each worker sends its results back in Marshal form.
FORK_MAP_MAX_ITEMS = 16_000   # positions that fit in a pipe's buffer (64 KiB), so the parent never blocks writing them

# gc: false turns the garbage collector off in the workers, for a block that allocates little: a collection marks the whole
# heap the worker shares with the parent, and so copies every page of it.
def fork_map(items, jobs, gc: true)
  return nil if jobs <= 1 || items.size < 2 || items.size > FORK_MAP_MAX_ITEMS

  jobs = items.size if jobs > items.size
  qr, qw = IO.pipe
  qw.binmode
  qw.write(Array.new(items.size) { |k| k }.pack("N*"))
  qw.close
  workers = []
  jobs.times do
    rd, wr = IO.pipe
    pid = Process.fork
    if pid.nil?
      # a worker never returns: a failure is its exit status (the parent then does the work itself)
      begin
        GC.disable unless gc
        rd.close
        wr.binmode
        res = []
        while true
          b = begin
            qr.sysread(4)
          rescue EOFError
            nil
          end
          break unless b

          k = b.unpack1("N")
          res << k << yield(items[k])
        end
        wr.write(Marshal.dump(res))
        wr.close
      rescue Exception => e # rubocop:disable Lint/RescueException
        $stderr.write("pathb-ir-opt-par: worker: #{e.class}: #{e.message}\n")
        exit!(1)
      end
      exit!(0)
    end
    wr.close
    workers << [pid, rd]
  end
  qr.close
  out = Array.new(items.size)
  ok = true
  workers.each do |pid, rd|
    rd.binmode
    data = rd.read
    rd.close
    st = Process.wait2(pid)[1]
    if st.success? && !data.empty?
      res = Marshal.load(data)
      j = 0
      while j < res.size
        out[res[j]] = res[j + 1]
        j += 2
      end
    else
      ok = false
    end
  end
  ok ? out : nil
end

# The functions of forms by position, heaviest first (form_weight; the first of equal weight first).
def heaviest_first(forms, idx)
  weight = {}
  idx.each { |i| weight[i] = form_weight(forms[i]) }
  idx.sort_by { |i| [-weight[i], i] }
end

# unswitch (--unswitch): a worker unswitches each of its functions after the scalar replacement (unswitch_function, the
# serial unswitch_pass's step for one function), and $unswitched is the loops they unswitched. A worker's function comes
# back as its text (show_to), which is what main writes: no later pass reads it unless --forward, which parses it again.
# (Sent back as forms, the parent's Marshal.load of the unrolled functions took longer than writing them.)
def sroa_pass(forms, jobs = 1, unswitch = false)
  sroa_pass_forked(forms, jobs, unswitch) || forms.map { |f| head(f) == "function" ? sroa_function_form(f) : f }
end

def sroa_pass_forked(forms, jobs, unswitch = false)
  return nil if jobs <= 1 || $unroll_limit

  idx = []
  forms.each_with_index { |f, i| idx << i if head(f) == "function" }
  return nil if idx.size < 2

  order = heaviest_first(forms, idx)
  res = fork_map(order, jobs) do |i|
    g = sroa_function_form(forms[i])
    r = unswitch ? unswitch_function(g) : [0, g]
    [r[0], show_to(+"", r[1])]
  end
  return nil unless res

  out = forms.dup
  done = 0
  order.each_with_index do |i, k|
    done += res[k][0]
    out[i] = res[k][1]
  end
  $unswitched = done if unswitch
  out
end

# The least work worth the workers of prune_names and inline_prefetch: PATHB_IR_OPT_FORK_MIN=0 forks them for any module
# (tests/pathb-ir-opt/run.sh, on small IR)
def fork_min(n)
  v = ENV["PATHB_IR_OPT_FORK_MIN"]
  v ? v.to_i : n
end

# prune_pass's names of each node (prune_node_names), on forked workers.
PRUNE_NAMES_MIN_NODES = 200   # below this prune_pass collects them itself

def prune_names(nodes, entries)
  jobs = $inline_jobs || 1
  return nil if jobs <= 1 || nodes.size < fork_min(PRUNE_NAMES_MIN_NODES)

  names = nodes.keys
  size = {}
  names.each { |n| size[n] = nodes[n].size }
  order = names.each_with_index.sort_by { |n, k| [-size[n], k] }.map { |n, _| n }
  memo = {}
  res = fork_map(order, jobs, gc: false) { |n| prune_node_names(nodes[n].drop(2), nodes, entries, memo).keys }
  return nil unless res

  out = {}
  order.each_with_index { |n, k| out[n] = res[k] }
  out
end

# inline_pass's facts of the forms changed since its last round (inline_form_facts), on forked workers: the inliner itself
# is serial (each caller reads the callees as the callers before it left them), but these walks of the rewritten functions
# are most of a round's time on a large module.
INLINE_PREFETCH_MIN_NODES = 200_000   # below this the walks cost less than the workers

def inline_prefetch(forms, fns, ref_cache, calls, ids)
  jobs = $inline_jobs || 1
  return if jobs <= 1

  idx = []
  forms.each_with_index do |f, i|
    next unless f.is_a?(Array)

    e = ref_cache[i]
    idx << i unless e && e[0].equal?(f)
  end
  return if idx.size < 2

  weight = {}
  nodes = 0
  idx.each do |i|
    weight[i] = fn_facts(forms[i])[1][:count] if head(forms[i]) == "function"
    weight[i] ||= 1
    nodes += weight[i]
  end
  return if nodes < fork_min(INLINE_PREFETCH_MIN_NODES)

  order = idx.sort_by { |i| [-weight[i], i] }
  res = fork_map(order, jobs, gc: false) { |i| inline_form_facts(forms[i], i, fns) }
  res&.each { |r| inline_store_facts(forms, r, ref_cache, calls, ids) }
end

begin
  exit(main(ARGV))
rescue FrozenError
  # a pass that changes a string literal in place (with the literals frozen by the second run): the passes run again with the
  # literals as Ruby makes them, when the input can be read again (nothing is written before the passes end)
  raise unless ENV["PATHB_IR_OPT_FROZEN"] == "1" && ARGV.any? { |a| !a.start_with?("--") } && !ARGV.include?("-")

  $stderr.write("pathb-ir-opt-par: a frozen string literal was changed; running again with PATHB_IR_OPT_FROZEN=0\n")
  exec({ "PATHB_IR_OPT_FROZEN" => "0" }, RbConfig.ruby, *(defined?(RubyVM::YJIT) && RubyVM::YJIT.enabled? ? ["--yjit"] : []),
       __FILE__, *ARGV)
end
