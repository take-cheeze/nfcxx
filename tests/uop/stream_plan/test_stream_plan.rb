#!/usr/bin/env ruby
# frozen_string_literal: true
# scripts/uopgen/stream_plan.rb on made-up machines: every plan is replayed, and nothing may touch bytes something else is using.
require_relative "../../../scripts/uopgen/stream_plan"

$checks = 0
def check(cond, msg)
  $checks += 1
  abort "FAIL: #{msg}" unless cond
end

A = UopGen::Arena
check(A.first_fit([], 10) == 0, "empty")
check(A.first_fit([[20, 30], [0, 10]], 10) == 10, "a gap that just fits, unsorted")
check(A.first_fit([[20, 30], [0, 10]], 11) == 30, "a gap too small")
check(A.first_fit([[0, 50], [10, 20]], 5) == 50, "one inside another")
check(A.first_fit([[0, 10]], 5, 64) == 64, "aligned")
check(A.place([[:a, 10, 0, 1], [:b, 10, 2, 3], [:c, 5, 1, 2]].map { |k, *r| [k.to_s, *r] })[1] == 15, "two in one place")
check(A.place([]) == [{}, 0], "nothing to place")

Buf = Struct.new(:name, :bytes, :at)
Step = Struct.new(:name, :loads, :bufs, :takes, :cycles, :banks, :fill, :chain, :bank)

$seen = Hash.new(0)

# What a chip would do with the plan: contents by byte range, each written by a copy or a step, and by bank. A step reads and writes until
# its :finish; one queued behind another starts at that one's.
def replay(plan, steps, machine, what)
  holds = [] # [buffer, from, to]
  banks = Array.new(machine.banks)
  coming = {} # queue -> buffer
  running = []
  ran = []
  put = lambda do |b|
    check(b.at && (b.at % machine.align).zero? && b.at + b.bytes <= machine.memory, "#{what}: #{b.name} at #{b.at}")
    holds.reject! { |o, lo, hi| !o.equal?(b) && lo < b.at + b.bytes && b.at < hi } # overwritten
    holds << [b, b.at, b.at + b.bytes] unless holds.any? { |o, *| o.equal?(b) }
  end
  has = ->(b) { holds.any? { |o, *| o.equal?(b) } }
  there = lambda do |s|
    s.loads.each_value { |_, b, _| check(has.(b) && coming.values.none? { |c| c.equal?(b) }, "#{what}: #{s.name} without #{b.name}") }
  end
  mine = ->(s) { (s.bank...s.bank + s.banks).to_a }
  begin_step = lambda do |s|
    there.(s)
    s.bufs.each do |b|
      first = steps.find { |o| o.bufs.any? { |c| c.equal?(b) } }.equal?(s)
      first && s.loads.values.none? { |l| l[1].equal?(b) } ? put.(b) : check(has.(b), "#{what}: #{b.name} was overwritten before #{s.name}")
    end
    s.bufs.each { |b| check(has.(b), "#{what}: #{s.name}'s buffers overlap") }
    ran << s
  end
  plan.each do |event, x, step|
    case event
    when :load
      check(!coming.key?(x), "#{what}: two copies on #{x}")
      check(running.size < 2, "#{what}: a copy before the step before is done")
      b = coming[x] = step.loads[x][1]
      running.flat_map(&:bufs).each { |o| check(o.equal?(b) || o.at + o.bytes <= b.at || b.at + b.bytes <= o.at, "#{what}: #{b.name} comes over #{o.name}") }
      put.(b)
    when :wait then check(coming.delete(x), "#{what}: nothing to wait for on #{x}")
    when :fill
      there.(x)
      check(x.bank >= 0 && x.bank + x.banks <= machine.banks, "#{what}: banks of #{x.name}")
      check(running.none? { |s| (mine.(s) & mine.(x)).any? }, "#{what}: #{x.name}'s banks are in use")
      $seen[:filled_ahead] += 1 if running.any?
      mine.(x).each { |i| banks[i] = x }
    when :run
      x.takes.each { |q| check(!coming.key?(q), "#{what}: #{x.name} takes a busy queue") }
      check(running.empty? || running.size == 1 && x.chain, "#{what}: #{x.name} runs into #{running.map(&:name)}")
      if x.fill then check(mine.(x).all? { |i| banks[i].equal?(x) }, "#{what}: #{x.name}'s banks")
      else mine.(x).each { |i| banks[i] = x }
      end
      check(x.fill || running.empty? || x.banks.zero?, "#{what}: #{x.name} programs banks beside another")
      begin_step.(x) if running.empty?
      $seen[:chained] += running.size
      running << x
    when :finish
      check(running.shift.equal?(x), "#{what}: #{x.name} is not what runs")
      running.each(&begin_step)
    end
  end
  check(ran.map(&:name) == steps.map(&:name) && coming.empty? && running.empty?, "#{what}: order, or something left")
end

# a chain of n steps with skips, each step with blobs on some of the queues
def program(rng, n, queues, align, banks)
  size = ->(k) { rng.rand(1..k) * align }
  out = Array.new(n) { |i| Buf.new("t#{i}", size.(20)) }
  (0...n).map do |i|
    loads = queues.select { rng.rand < 0.6 }.to_h do |q|
      b = Buf.new("#{q}#{i}", size.(30))
      [q, [i, b, b.bytes]]
    end
    takes = queues.reject { |q| loads.key?(q) || rng.rand < 0.7 }
    reads = i.zero? ? [] : [out[i - 1], out[rng.rand(i)]].uniq
    used = banks.zero? ? 0 : rng.rand(0..banks)
    fill = used.positive? && rng.rand < 0.8 ? rng.rand(1..40) : nil
    Step.new("s#{i}", loads, [out[i], *reads, *loads.values.map { |l| l[1] }], takes, rng.rand(1..200), used, fill,
             rng.rand < 0.8 && (used.zero? || !fill.nil?))
  end
end

rng = Random.new(1)
kinds = Hash.new(0)
400.times do |t|
  align = [1, 64, 128][t % 3]
  queues = [%i[dma], %i[weights input], []][t / 3 % 3]
  banks = [0, 4, 2, 8][t % 4]
  steps = program(rng, rng.rand(1..25), queues, align, banks)
  roomy = UopGen::Machine.new(memory: 1 << 30, queues:, align:, rate: align, banks:)
  plan = UopGen::StreamPlan.new(roomy, steps)
  replay(plan, steps, roomy, "roomy #{t}")
  queues.each do |q|
    with = steps.each_index.select { |i| steps[i].loads.key?(q) }
    with.each_cons(2) { |a, b| check(plan.start(q, b) <= a, "roomy #{t}: a copy that does not hide") }
  end
  # less and less memory, until it cannot do
  bytes = plan.bytes
  loop do
    m = UopGen::Machine.new(memory: bytes - align, queues:, align:, rate: align, banks:)
    plan = UopGen::StreamPlan.new(m, steps)
    check(plan.bytes <= m.memory, "tight #{t}: more memory than there is")
    replay(plan, steps, m, "tight #{t}")
    kinds[:tight] += 1
    bytes = plan.bytes
  rescue UopGen::StreamPlan::Overflow
    kinds[:overflow] += 1
    break
  end
end
check(kinds[:tight] > 200 && kinds[:overflow] == 400 && $seen.values_at(:chained, :filled_ahead).min > 200, "cases: #{kinds} #{$seen}")
puts "test_stream_plan: #{$checks} checks passed (#{kinds[:tight]} plans in less memory)"
