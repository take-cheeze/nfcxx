#!/usr/bin/env ruby
# frozen_string_literal: true

# ptxas-occupancy.rb PTXAS -arch=sm_NN IN.ptx -o OUT.cubin: ptxas, then once more with a register cap for the kernels that
# miss one more block per SM by at most one allocation step (8 registers a thread), or a quarter more blocks by at most a
# fifth of their registers. The device driver runs it in place of
# ptxas (scripts/nfcxx-cuda-device.rb; NFCXX_CUDA_OCCUPANCY=0 runs ptxas alone).
#
# A kernel with __launch_bounds__ (.maxntid N in the PTX) leaves ptxas free to use up to 255 registers a thread, and it
# picks a count from its own schedule, which can land just over an occupancy step: llama.cpp's fused-gate mul_mat_vec_q
# (128 threads) took 88 registers, five blocks per SM, where 80 give six and ptxas fits the kernel in 80 without spilling
# (22.4 -> 19.3 us per call for the FFN's 1216 blocks; nvcc's code takes 96 registers, five blocks, 21.2 us). For each
# such entry (no .maxnreg of its own) that keeps fewer than half the SM's warps resident, the PTX gets `.maxnreg C`, C the
# most registers that still give the next block, and ptxas runs again; a cap is kept only where that compile spills
# nothing and its stack frame is no larger, else the entry is compiled as it was. Registers are counted as the GPU
# allocates them (in steps of 8 a thread, 16K in each of the SM's four partitions), with the SM's warp and block limits and the kernel's static shared
# memory; a kernel whose next block is not reachable that way, or further away, is left alone. InstantGS's backward render
# (blocks of one warp) took 114 registers, 16 warps per SM; in 96, nvcc's count, 20 run and it spills nothing. A kernel with
# half the warps or more already hides its latency: the q4_0 mul_mat_vec_q without the gate (10 blocks of 4 warps, 40
# of 48) capped from 48 to 40 registers took 9.93 us per call in decode instead of 9.69. Only performance changes: the
# code is the same program either way.
#
# The second ptxas run sees the same input and flags but the caps, so a failure of the first is reported as ptxas's own.
# ptxas's messages (warnings) are printed once, from the run whose cubin is kept, without the -v lines this script adds.

require "fileutils"
require "open3"
require "tmpdir"

def fail_with(out, status)
  $stderr.write(out)
  exit(status.exitstatus || 1)
end

ptxas, *args = ARGV
abort "usage: ptxas-occupancy.rb PTXAS ARGS... IN.ptx -o OUT.cubin" if ptxas.nil?
oi = args.index("-o")
src = args.find { |a| a.end_with?(".ptx") }
arch = args.find { |a| a.start_with?("-arch=sm_") }
if oi.nil? || src.nil? || arch.nil?
  exec(ptxas, *args)
end
out = args[oi + 1]
sm = arch[/sm_(\d+)/, 1].to_i

# the SM's limits: registers (64K on every target since sm_50), warps, blocks, shared memory per SM in bytes
max_warps = case sm
            when 75 then 32
            when 80, 90, 100, 101, 103, 110 then 64
            else 48
            end
max_blocks = case sm
             when 75 then 16
             when 86, 87, 89, 120, 121 then (sm == 86 ? 16 : 24)
             else 32
             end
smem_sm = case sm
          when 75 then 64 * 1024
          when 80, 87 then 164 * 1024
          when 90, 100, 101, 103, 110 then 228 * 1024
          else 100 * 1024
          end

# ptxas -v's report: entry => {regs:, spill:, stack:, smem:}
def report(text)
  r = {}
  cur = nil
  text.each_line do |l|
    if l =~ /Compiling entry function '([^']+)'/
      cur = $1
      r[cur] = {}
    elsif l =~ /Function properties for (\S+)/
      cur = r.key?($1) ? $1 : nil
    elsif cur && l =~ /(\d+) bytes stack frame, (\d+) bytes spill stores, (\d+) bytes spill loads/
      r[cur][:stack] = $1.to_i
      r[cur][:spill] = $2.to_i + $3.to_i
    elsif cur && l =~ /Used (\d+) registers/
      r[cur][:regs] = $1.to_i
      r[cur][:smem] = l[/(\d+) bytes smem/, 1].to_i
    end
  end
  r
end

# ptxas's own messages: the lines -v adds are "ptxas info" lines and the properties under them
def messages(text)
  text.lines.reject { |l| l.start_with?("ptxas info") || l =~ /\A\s+\d+ bytes stack frame/ }.join
end

ptx = File.read(src)
# entry => its thread count (.maxntid, the product of its dimensions), for the entries without .maxnreg
bounds = {}
ptx.scan(/^(?:\.visible\s+|\.weak\s+)?\.entry\s+(\S+?)\s*\((.*?)\)\s*((?:\.\w+[^\n{]*\n)*)\{/m) do |name, _params, dirs|
  next if dirs.include?(".maxnreg")
  m = dirs[/\.maxntid\s+([\d,\s]+)/, 1] or next
  bounds[name] = m.split(",").map(&:to_i).reject(&:zero?).inject(1, :*)
end

v = args.dup
v.insert(0, "-v")
begin
  first, status = Open3.capture2e(ptxas, *v)
rescue SystemCallError => e   # no toolkit at CUDA_HOME: the message and status of a shell that finds no such command
  warn "nfcxx: cannot run ptxas: #{e.message}"
  exit 127
end
fail_with(first, status) unless status.success?
rep = report(first)

# A warp's registers are in one of the SM's four partitions, 16K each: the warps that fit are those of a partition, times four. (One
# pool of 64K gives the same for blocks of 4 warps, but 18 warps at 112 registers, where 16 run.)
PARTITIONS = 4
PARTITION_REGS = 65536 / PARTITIONS
blocks = lambda do |regs, warps, smem|
  fit = PARTITIONS * (PARTITION_REGS / ((regs + 7) / 8 * 8 * 32))
  b = [fit / warps, max_warps / warps, max_blocks].min
  b = [b, smem_sm / (smem + 1024)].min if smem.positive?
  b
end
caps = {}
bounds.each do |name, threads|
  e = rep[name] or next
  next unless e[:regs] && e[:spill]&.zero?
  warps = (threads + 31) / 32
  now = blocks.call(e[:regs], warps, e[:smem])
  # a kernel that already keeps half the SM's warps resident has the latency hiding a block more would add (the fused-gate
  # mul_mat_vec_q at 80 registers, 6 blocks of 4 warps of 48: capped to 72 for 7 blocks its 1216-block launch took 20.5
  # instead of 18.8 us)
  next if now * warps * 2 >= max_warps
  nxt = now + 1
  next if nxt * warps > max_warps || nxt > max_blocks
  next if e[:smem].positive? && nxt * (e[:smem] + 1024) > smem_sm
  cap = PARTITION_REGS / ((nxt * warps + PARTITIONS - 1) / PARTITIONS * 32) / 8 * 8
  cap = 255 if cap > 255
  # one allocation step, or a fifth of the registers for a quarter more blocks (120 to 96: a fifth warp in each partition)
  have = (e[:regs] + 7) / 8 * 8
  far = blocks.call(cap, warps, e[:smem]) * 4 >= now * 5 ? have / 5 : 8
  next if cap < 32 || have - cap > [8, far].max || cap >= e[:regs]
  caps[name] = cap
end

with_caps = lambda do |cs|
  cs.reduce(ptx) do |text, (name, cap)|
    text.sub(/^((?:\.visible\s+|\.weak\s+)?\.entry\s+#{Regexp.escape(name)}\s*\(.*?\)\s*(?:\.\w+[^\n{]*\n)*?\.maxntid[^\n]*\n)/m) do
      "#{$1}.maxnreg #{cap}\n"
    end
  end
end

if caps.empty?
  $stderr.write(messages(first))
  exit 0
end

Dir.mktmpdir("ptxas-occupancy") do |dir|
  keep = caps
  2.times do
    tptx = File.join(dir, "capped.ptx")
    tbin = File.join(dir, "capped.cubin")
    File.write(tptx, with_caps.call(keep))
    targs = args.map { |a| a == src ? tptx : (a == out ? tbin : a) }
    second, st2 = Open3.capture2e(ptxas, "-v", *targs)
    # a failure with the caps: the first run's cubin stands
    break unless st2.success?
    rep2 = report(second)
    good = keep.select do |name, _|
      e2 = rep2[name]
      e2 && e2[:spill]&.zero? && e2[:stack].to_i <= rep[name][:stack].to_i
    end
    if good.size == keep.size
      FileUtils.mv(tbin, out)
      $stderr.write(messages(second))
      exit 0
    end
    keep = good
    break if keep.empty?
  end
end
$stderr.write(messages(first))
exit 0
