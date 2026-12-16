# Thread::Queue (Queue) core operations
q = Queue.new
q.push(:a)
q << :b
q.enq(:c)
r = [
  q.empty?,
  q.size,
  q.length,
  q.num_waiting,
  q.pop,
  q.deq,
  q.shift,
  q.empty?,
  q.closed?,
]
q2 = Thread::Queue.new([10, 20])
r += [q2.pop, q2.size, q2.clear.empty?]
q2.close
r += [q2.closed?, q2.pop]
r
