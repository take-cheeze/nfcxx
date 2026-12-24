#!/usr/bin/env ruby
# frozen_string_literal: true
# The tables of scripts/uopgen/targets/hexagon_convnext.rb, without a board: a run always finishes, no weight is overwritten while
# something still reads it, every matrix job reads its own weights, and the GELU table is within fp16's reach.
require_relative "../../../scripts/uopgen/targets/hexagon_convnext"

HC = UopGen::HexagonConvNeXt
TILE = HC::TILE
$checks = 0
def check(ok, what)
  $checks += 1
  return if ok

  warn "FAIL: #{what}"
  exit 1
end

def overlap?(a, n, b, m) = a < b + m && b < a + n

# weight offsets as export.py lays them out: {name => offset}, and {bias table offset => [weight offset, inputs' tiles]}
def layout(depths)
  at, of, pos = {}, {}, 0
  put = lambda do |name, bytes|
    at[name] = pos
    pos += (bytes + 127) / 128 * 128
  end
  linear = lambda do |name, kt, nt|
    put.call("#{name}.w", kt * nt * TILE)
    put.call("#{name}.b", nt * 256)
    nt.times { |n| of[at["#{name}.b"] + n * 256] = [at["#{name}.w"] + n * kt * TILE, kt] }
  end
  linear.call("stem", 2, 3)
  put.call("stem.gain", 384)
  put.call("stem.offset", 384)
  HC.stages.each_with_index do |st, s|
    linear.call("down#{s}", st.ct * 2, st.ct) if s.positive?
    depths[s].times do |i|
      q = "s#{s}.#{i}"
      s < 2 ? linear.call("#{q}.dw", 21, st.ct * 4) : put.call("#{q}.dw", st.ct * 50 * 128)
      linear.call("#{q}.1", st.ct, st.ct * 4)
      linear.call("#{q}.2", st.ct * 4, st.ct)
      put.call("#{q}.gamma", st.c * 16)
    end
  end
  linear.call("head", 24, 32)
  [at, of]
end

def check_plan(depths, repeats, stop: nil)
  at, of = layout(depths)
  plan = HC::Plan.new(depths, repeats, at, stop: stop)
  tasks, jobs, loads = plan.tasks, plan.jobs, plan.loads
  what = "depths #{depths}, passes #{repeats}#{stop && ", stop #{stop}"}"

  # one helper that takes the tasks in order, one matrix thread, one queue of loads: with more helpers no task waits longer
  t = j = l = 0
  loop do
    before = [t, j, l]
    l += 1 while l < loads.size && loads[l].jobs <= j
    t += 1 while t < tasks.size && tasks[t].hi <= t && tasks[t].jobs <= j && tasks[t].loads <= l
    j += 1 while j < jobs.size && jobs[j].hi <= t && jobs[j].loads <= l && loads[l...l + 1].none? { |x| x.jobs <= j }
    break if [t, j, l] == before
  end
  check([t, j, l] == [tasks.size, jobs.size, loads.size], "#{what}: stuck at task #{t} of #{tasks.size}, job #{j} of #{jobs.size}, load #{l} of #{loads.size}")
  check(tasks.each_with_index.all? { |x, i| x.hi <= i }, "#{what}: a task waits for a later one")

  size = HC::VTCM_KB * 1024
  check(loads.all? { |x| x.dst >= 0 && x.dst + x.bytes <= size }, "#{what}: a load past the VTCM")
  check(loads.each_cons(2).all? { |a, b| a.jobs <= b.jobs }, "#{what}: loads out of order")
  jobs.each_with_index do |x, i|
    dw = x.kt.zero?
    kt, nn = dw ? [21, x.stride] : [x.kt, x.nn]
    bytes = kt * nn * TILE
    src, inputs = of.fetch(x.bias)
    check(inputs == kt, "#{what}: job #{i}: #{kt} input tiles, its bias table's matrix has #{inputs}")
    # a load that may start before this job has run, and that the job does not wait for, must not touch what the job uses
    early = loads[x.loads..].take_while { |y| y.jobs <= i }
    out = [x.o, dw ? (x.nn.zero? ? 4 : 1) * x.stride * TILE : x.nt * x.stride * TILE]
    used = [[x.w, bytes], out]
    used << [x.a, x.nt * kt * TILE] unless dw
    used.each { |(a, n)| check(early.none? { |y| overlap?(a, n, y.dst, y.bytes) }, "#{what}: job #{i}: a load overwrites what it uses") }
    # the bytes at w: from the last load there (the scaled second layers' are written by tasks)
    by = loads[0...x.loads].select { |y| overlap?(x.w, bytes, y.dst, y.bytes) }.last
    next if x.loads.zero? && x.kt > 2

    check(by && by.src + (x.w - by.dst) == src && by.dst + by.bytes >= x.w + bytes, "#{what}: job #{i} reads another matrix")
  end
  tasks.each_with_index do |x, i|
    next unless x.kind == :scale_w

    k, w, = x.p
    n = k * HC.stages[x.s].ct * 4 * TILE
    by = loads[0...x.loads].select { |y| overlap?(w, n, y.dst, y.bytes) }.last
    check(by && by.dst == w && by.bytes == n, "#{what}: task #{i} scales weights that are not there")
  end
  plan
end

# what is live at the same time in a stage, and across a downsampling, does not overlap
def check_areas
  kb = 1024
  st = HC.stages
  map = lambda do |s|
    x = st[s]
    n = s < 2 ? x.ct * x.h * x.wp : x.ct * (x.h + 6) * 2 * (x.wp + 4)
    [HC::PLANE_AT[s] * kb, n * 128]
  end
  4.times do |s|
    x = st[s]
    areas = { "bias" => [0, 256 * [x.ct * 4, 96].min], "A" => [HC::AT_AT * kb, x.t * x.ct * TILE], "Y" => [HC::Y_AT * kb, x.t * x.ct * 4 * TILE],
              "map" => map.call(s) }
    areas["R"] = [HC::R_AT * kb, [x.t * x.ct, s < 2 ? 7 * (s.zero? ? 4 : 1) * x.ct * 4 : 0].max * TILE]
    areas["blocks"] = [HC::BLOCKS_AT * kb, x.ct * 4 * 13 * (s.zero? ? 6 : 3) * TILE] if s < 2
    HC::WEIGHTS_AT[s].each_with_index { |(a, b), i| areas["weights #{i}"] = [a * kb, (b - a) * kb] }
    areas.to_a.combination(2) do |(n, a), (m, b)|
      check(!overlap?(*a, *b), "stage #{s + 1}: #{n} and #{m} overlap")
    end
    check(areas.values.all? { |(a, n)| a + n <= HC::VTCM_KB * kb }, "stage #{s + 1}: past the VTCM")
    next if s == 3

    down = [HC::AT_AT * kb, st[s + 1].t * x.ct * 4 * TILE]
    check(!overlap?(*map.call(s), *map.call(s + 1)), "the maps of stages #{s + 1} and #{s + 2} overlap")
    check(down[0] + down[1] <= HC::R_AT * kb, "downsampling #{s + 1}'s input reaches its output")
  end
end

def gelu(x) = x * (1 + Math.erf(x / Math.sqrt(2))) / 2

def check_gelu
  c = HC.gelu_tables
  check(c.flatten.all? { |v| v.between?(-32_768, 32_767) }, "a GELU coefficient past 16 bits")
  mulr = ->(a, b) { (2 * a * b + 0x8000) >> 16 }
  worst = (0..32_752).step(3).map do |q|
    seg, f = q >> 11, ((q & 2047) << 5) - 32_768
    b = [c[0][seg] + mulr.call(f, c[1][seg] + mulr.call(f, c[2][seg])), 8].max / 131_072.0
    x = q / 8192.0
    [(x - b - gelu(x)).abs, (-b - gelu(-x)).abs].max
  end.max
  check(worst < 2.0e-4, "GELU is off by #{worst}")
end

check_areas
check_gelu
plan = check_plan([3, 3, 3, 1], [4, 4, 4, 4])
check(plan.tasks.count { |x| x.kind == :grn } == 40, "40 blocks in LC-U4")
check_plan([3, 3, 3, 1], [1, 1, 3, 3])
[1, 2, 13, 14, 15, 27, 28, 40, 41].each { |n| check_plan([3, 3, 3, 1], [4, 4, 4, 4], stop: n) }
puts "test_plan: #{$checks} checks passed"
