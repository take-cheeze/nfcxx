# Mutex, Thread::Mutex, Monitor and MonitorMixin of a program on one thread: synchronize yields with the lock held and
# releases it however the block ends; a Mutex is not re-entrant (ThreadError), a Monitor is
require "monitor"
class Counter
  include MonitorMixin
  def initialize
    mon_initialize
    @n = 0
  end
  def bump
    synchronize do
      @n += 1
      synchronize { @n += 10 }
    end
  end
  def locked_inside
    synchronize { mon_locked? }
  end
  attr_reader :n
end
def first_big(m, list)
  list.each do |x|
    m.synchronize do
      return x if x > 2
    end
  end
  nil
end
r = []
m = Mutex.new
r << m.locked? << m.synchronize { m.locked? } << m.locked? << m.synchronize { 42 } << m.class << Thread::Mutex.new.class
r << m.lock.equal?(m) << m.locked? << m.owned? << m.try_lock << m.unlock.equal?(m) << m.try_lock << m.locked?
m.unlock
r << begin
  m.synchronize { raise ArgumentError, "inside" }
rescue ArgumentError => e
  [e.message, m.locked?]
end
r << begin
  m.synchronize { m.lock }
rescue ThreadError => e
  [e.class, e.message, m.locked?]
end
r << begin
  m.unlock
rescue ThreadError => e
  [e.message, m.locked?]
end
r << [1, 2, 3].map { |x| m.synchronize { next x * 2 } } << [1, 5, 2].each { |x| break x if m.synchronize { x > 3 } }
r << first_big(m, [1, 4, 5]) << m.locked?
mon = Monitor.new
r << mon.synchronize { mon.synchronize { mon.mon_locked? } } << mon.mon_locked? << mon.mon_synchronize { :ok }
mon.mon_enter
mon.mon_enter
r << mon.mon_owned?
mon.mon_exit
mon.mon_exit
r << mon.mon_locked?
c = Counter.new
c.bump
c.bump
r << c.n << c.locked_inside << c.mon_locked? << c.is_a?(MonitorMixin)
r
