# Transfers while the collector runs: the root waits in a transfer while fibers allocate (it is a root though no fiber
# resumed it), a fiber waiting in a transfer keeps its frames' values, the values passed are live across the switch, a
# fiber that resumed another and is left by its transfer is traced through its Fiber object, and fibers dropped while
# they wait in a transfer are freed.
root = Fiber.current
keep = (1..20).map { |i| "root-#{i}" }
workers = []
3.times do |w|
  workers << Fiber.new do |seed|
    acc = []
    v = seed
    10.times do |i|
      acc << ("w#{w}-#{i}-" + v.to_s) * 2
      junk = (1..20).map { |j| [j.to_s] * 2 }
      v = root.transfer([w, i, acc.size + junk.size, acc.last])
    end
    acc.map { |s| s.size }.inject { |a, b| a + b }
  end
end
log = []
10.times do |i|
  workers.each_with_index do |f, w|
    got = f.transfer(i == 0 ? "seed#{w}" : "#{i}" * 3)
    log << got[2]
    log << got[3].size
  end
end
sizes = workers.map { |f| f.transfer("last") }

# a fiber that resumed another, which transfers to the root and is later transferred to: its block's end returns to the
# root, and the fiber that resumed it waits on (traced through its Fiber object)
inner = nil
outer = Fiber.new do
  held = (1..10).map { |i| i.to_s * 4 }
  inner = Fiber.new { r = root.transfer(["from inner"] * 3); [r, "inner end"] }
  a = inner.resume
  [a, held.size]
end
first = outer.transfer
junk = (1..200).map { |i| [i.to_s] * 3 }
second = inner.transfer(["back"] * 2)

dropped = 0
150.times do |i|
  g = Fiber.new { |x| root.transfer([x.to_s] * 40); :never }
  dropped += g.transfer(i).size
end
more = (1..300).map { |i| "x#{i}" }
res = [keep.size, keep.last, log.size, log.inject { |a, b| a + b }, sizes, first, second, outer.alive?, inner.alive?]
res + [dropped, more.last, junk.size]
