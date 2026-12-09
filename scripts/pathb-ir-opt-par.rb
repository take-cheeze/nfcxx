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
$pathb_ir_opt_lib = true
require_relative "pathb-ir-opt"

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

exit(main(ARGV))
