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

def sroa_pass(forms, jobs = 1)
  sroa_pass_forked(forms, jobs) || forms.map { |f| head(f) == "function" ? sroa_function_form(f) : f }
end

def sroa_pass_forked(forms, jobs)
  return nil if jobs <= 1 || $unroll_limit

  idx = []
  forms.each_with_index { |f, i| idx << i if head(f) == "function" }
  return nil if idx.size < 2

  jobs = idx.size if jobs > idx.size
  weight = {}
  idx.each { |i| weight[i] = form_weight(forms[i]) }
  shares = []
  load = []
  jobs.times do
    shares << []
    load << 0
  end
  rest = idx.dup
  until rest.empty?
    best = 0
    k = 1
    while k < rest.size
      best = k if weight[rest[k]] > weight[rest[best]]
      k += 1
    end
    i = rest.delete_at(best)
    w = 0
    k = 1
    while k < jobs
      w = k if load[k] < load[w]
      k += 1
    end
    shares[w] << i
    load[w] += weight[i]
  end
  workers = []
  shares.each do |share|
    rd, wr = IO.pipe
    pid = Process.fork
    if pid.nil?
      rd.close
      wr.binmode
      res = []
      share.each { |i| res << sroa_function_form(forms[i]) }
      wr.write(Marshal.dump(res))
      wr.close
      exit!(0)
    end
    wr.close
    workers << [pid, rd, share]
  end
  out = forms.dup
  ok = true
  workers.each do |pid, rd, share|
    rd.binmode
    data = rd.read
    rd.close
    st = Process.wait2(pid)[1]
    if st.success? && !data.empty?
      res = Marshal.load(data)
      k = 0
      while k < share.size
        out[share[k]] = res[k]
        k += 1
      end
    else
      ok = false
    end
  end
  ok ? out : nil
end

exit(main(ARGV))
