#!/usr/bin/env ruby
# frozen_string_literal: true
# scripts/uopgen/targets/vtcm_plan.rb: schedules run in random interleavings, with every thread and the DMA engine as slow or as fast
# as they like. Two buffers that share memory must never be in use at once, nor in turns (one's contents would be lost).
require_relative "../../../scripts/uopgen/targets/hexagon_convnext"
VP = UopGen::VTCMPlan
HC = UopGen::HexagonConvNeXt
Task = Struct.new(:lo, :hi, :jobs, :loads)
Load = Struct.new(:jobs)
$checks = 0
def check(ok, what)
  $checks += 1
  return if ok

  warn "FAIL: #{what}"
  exit 1
end

# one run: {entry => [start, end]}. threads take the tasks in order; jobs run one after another; a load may start once its jobs have
# run, and (as the runtime's load_done) counts as done when those before it are
def run(tasks, jobs, loads, threads, rng)
  long = -> { rng.rand < 0.1 ? rng.rand * 50 : rng.rand }
  t_at, j_at, l_at = [], [], []
  free = Array.new(threads, 0.0)
  all = ->(xs) { xs.map(&:last).max || 0.0 }
  loads_end = ->(n) { all.call(l_at.first(n)) }
  matrix = 0.0
  begin
    before = [t_at.size, j_at.size, l_at.size]
    while l_at.size < loads.size && loads[l_at.size].jobs <= j_at.size
      a = all.call(j_at.first(loads[l_at.size].jobs)) + long.call * rng.rand(2)
      l_at << [a, a + long.call]
    end
    while t_at.size < tasks.size && (x = tasks[t_at.size]).jobs <= j_at.size && x.loads <= l_at.size
      k = free.index(free.min)
      a = [free[k], all.call(t_at[x.lo...x.hi]), all.call(j_at.first(x.jobs)), loads_end.call(x.loads)].max
      t_at << [a, free[k] = a + long.call]
    end
    while j_at.size < jobs.size && (x = jobs[j_at.size]).hi <= t_at.size && x.loads <= l_at.size
      a = [matrix, all.call(t_at[x.lo...x.hi]), loads_end.call(x.loads)].max
      j_at << [a, matrix = a + long.call]
    end
  end until [t_at.size, j_at.size, l_at.size] == before
  t_at + j_at + l_at
end

# [pairs of buffers that share memory, those of them that some run used at once or in turns]
def clashes(tasks, jobs, loads, sizes, uses, at, runs, rng)
  shared = sizes.keys.combination(2).select { |a, b| at[a] < at[b] + sizes[b] && at[b] < at[a] + sizes[a] }
  bad = runs.times.flat_map do |i|
    times = run(tasks, jobs, loads, 1 + i % 4, rng)
    span = uses.transform_values { |es| [es.map { |e| times[e][0] }.min, es.map { |e| times[e][1] }.max] }
    shared.select { |a, b| span[a][0] < span[b][1] && span[b][0] < span[a][1] }
  end
  [shared.size, bad.uniq]
end

# by hand: job 0 makes b from a, task 0 turns b into c, load 0 may start after job 0
order = VP::Order.new([Task.new(0, 0, 1, 0)], [Task.new(0, 0, 0, 0), Task.new(0, 1, 0, 1)], [Load.new(1)])
check(order.before?(order.job(0), order.task(0)) && order.before?(order.job(0), order.load(0)), "what waits for a job")
check(!order.before?(order.task(0), order.load(0)) && !order.before?(order.load(0), order.task(0)), "a task and a load beside each other")
check([order.task(0), order.load(0), order.job(0)].all? { |e| order.before?(e, order.job(1)) }, "a job waits for all three")
uses = { a: [order.job(0)], b: [order.job(0), order.task(0)], c: [order.task(0), order.job(1)], w: [order.load(0), order.job(1)] }
at = VP.place({ a: 4096, b: 4096, c: 4096, w: 2048 }, uses, order, 12_288)
check(at && at[:a] == 0 && at[:b] == 4096 && at[:c] == 0 && at[:w] == 8192, "a and c share memory, w only fits past b: #{at}")
check(VP.place({ a: 4096, b: 4096, c: 4096, w: 2048 }, uses, order, 8192).nil?, "no room for w")
stuck = begin
  VP::Order.new([Task.new(0, 0, 1, 0)], [Task.new(0, 1, 0, 0)], [])
rescue VP::Error => e
  e.message
end
check(stuck.is_a?(String) && stuck.include?("task 0 of 1"), "a task and a job that wait for each other: #{stuck}")

# random schedules
rng = Random.new(1)
shared = 0
wrong = 0
150.times do |n|
  tasks, jobs, loads = [], [], []
  40.times do
    case rng.rand(3)
    when 0
      hi = rng.rand(tasks.size + 1)
      tasks << Task.new([hi - rng.rand(4), 0].max, hi, rng.rand(jobs.size + 1), rng.rand(loads.size + 1))
    when 1
      hi = rng.rand(tasks.size + 1)
      jobs << Task.new([hi - rng.rand(4), 0].max, hi, 0, rng.rand(loads.size + 1))
    else loads << Load.new([rng.rand(jobs.size + 1), loads.last&.jobs || 0].max)
    end
  end
  order = VP::Order.new(tasks, jobs, loads)
  uses = (0...14).to_h { |b| [b, Array.new(1 + rng.rand(3)) { rng.rand(40) }.uniq] }
  sizes = uses.transform_values { 2048 * (1 + rng.rand(6)) }
  at = VP.place(sizes, uses, order, 1 << 30)
  check(at.values.all? { |a| (a % 2048).zero? }, "schedule #{n}: alignment")
  k, bad = clashes(tasks, jobs, loads, sizes, uses, at, 40, rng)
  check(bad.empty?, "schedule #{n}: #{bad}")
  shared += k
  # the check itself: everything at address 0 must clash
  wrong += clashes(tasks, jobs, loads, sizes, uses, at.transform_values { 0 }, 40, rng)[1].size
end
check(shared > 500, "only #{shared} pairs share memory")
check(wrong > 500, "only #{wrong} clashes found when every buffer has the same address")

# Looped ConvNeXt's plan, its own tables and buffers
class HC::Plan
  attr_reader :input
  alias_method :place_only, :place
  def place
    @input = [@tasks, @jobs, @loads].map { |x| x.map(&:dup) }
    place_only
  end
end
module Catch
  attr_reader :args

  def place(*args, **kw)
    @args = args
    super
  end
end
VP.singleton_class.prepend(Catch)
at = Class.new(Hash) { def fetch(name) = self[name] ||= size * (1 << 24) }.new # (weight offsets do not matter here)
plan = HC::Plan.new([3, 3, 3, 1], [1, 1, 3, 3], at)
sizes, uses, = VP.args
where = sizes.keys.to_h { |b| [b, plan.address(b)] }
k, bad = clashes(plan.tasks, plan.jobs, plan.loads, sizes, uses, where, 12, rng)
check(k > 100 && bad.empty?, "ConvNeXt: #{k} pairs share memory, at once: #{bad.first(4)}")
# a dependency less: the last downsampling's matrix jobs no longer wait for its input
j = plan.jobs.dup
first = plan.tasks.index { |x| x.kind == :down && x.s == 2 }
j.map! { |x| x.lo == first ? x.dup.tap { |y| y.lo = y.hi = 0 } : x }
t = plan.tasks.map { |x| x.jobs.positive? && x.kind == :down_out ? x.dup.tap { |y| y.jobs = 0 } : x }
check(clashes(t, j, plan.loads, sizes, uses, where, 12, rng)[1].any?, "a plan without its waits passes")
puts "test_vtcm_plan: #{$checks} checks passed"
