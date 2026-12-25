# Thread: green threads that switch where one waits (join, value, sleep, Queue, Mutex, ConditionVariable, Monitor)
require "monitor"
t = Thread.new(3) { |x| Thread.current[:k] = 5; x + 1 }
p t.value, t.join.equal?(t), t.alive?, t.status, t[:k], Thread.current[:k]
t = Thread.new { raise "boom" }
t.report_on_exception = false
begin; t.join; rescue => e; p e.message; end
p t.status
q = Queue.new
log = []
w = Thread.new { while (x = q.pop); log << x; end; log << :done }
3.times { |i| q << i }
q << nil
w.join
p log
m = Mutex.new
a = Thread.new { m.synchronize { log << :a1; sleep 0.02; log << :a2 } }
b = Thread.new { sleep 0.005; m.synchronize { log << :b } }
[a, b].each(&:join)
p log.last(3)
c = ConditionVariable.new
ready = false
r = Thread.new { m.synchronize { c.wait(m) until ready; :ready } }
sleep 0.01
p r.status, m.locked?
m.synchronize { ready = true; c.signal }
p r.value
p Thread.new { sleep }.join(0.01)
z = Thread.new { begin; sleep; ensure; log << :ensured; end }
sleep 0.005
z.kill.join
p log.last, z.alive?, z.status
z = Thread.new { begin; sleep; rescue ArgumentError => e; e.message; end }
sleep 0.005
z.raise(ArgumentError, "poked"); p z.value
p m.synchronize { c.wait(m, 0.01); 1 }
m2 = Monitor.new
mc = m2.new_cond
items = []
con = Thread.new { m2.synchronize { mc.wait_until { !items.empty? }; items.shift } }
sleep 0.002
m2.synchronize { items << 7; mc.signal }
p con.value
e = Enumerator.new { |y| y << Thread.new { 1 }.value; y << 2 }
p e.next, e.next
p Thread.new { e2 = Enumerator.new { |y| y << 5; sleep 0.001; y << 6 }; [e2.next, e2.next] }.value
p Thread.list.size >= 1, Thread.main == Thread.current
p Thread.new { Thread.current.name = "w"; Thread.current.name }.value
Thread.new { Thread.current.thread_variable_set(:v, 1) }.join
p Thread.current.thread_variable_get(:v)
s = Time.now; 5.times.map { Thread.new { sleep 0.05 } }.each(&:join); p Time.now - s < 0.2
x = Thread.new { Thread.stop; :woke }
sleep 0.002; x.wakeup; p x.value
begin; Thread.new; rescue ThreadError => e; p e.message; end
begin; m.unlock; rescue ThreadError => e; p e.message; end
m.lock
Thread.new { begin; m.unlock; rescue ThreadError => e; p e.message; end; p m.owned?, m.try_lock, m.locked? }.join
p m.owned?
m.unlock
q.close; p q.pop, Thread.new { q.pop }.value
p [1, 2].join("-"), Thread.new { "ok" }.value
r = Thread.new { Thread.pass; Thread.exit; 1 }; p r.value
p catch(:x) { Thread.new { 1 }.join; throw :x, 9 }
