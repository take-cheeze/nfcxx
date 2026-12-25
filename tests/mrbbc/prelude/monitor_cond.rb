# frozen_string_literal: true

# new_cond of a Monitor and of an object that includes MonitorMixin (ActiveSupport::Concurrency::ShareLock)
require "monitor"
class Lock
  include MonitorMixin
  def initialize
    super()
    @cv = new_cond
    @count = 0
  end

  def add
    synchronize do
      @count += 1
      @cv.broadcast
      @cv.wait_while { @count > 5 }
      @cv.wait_until { @count > 0 }
      @cv.signal
      @count
    end
  end

  def outside = @cv.signal
end
lock = Lock.new
p lock.add, lock.add
begin
  lock.outside
rescue ThreadError => e
  p e.message
end
m = Monitor.new
c = m.new_cond
p c.class, m.synchronize { c.wait(0.001) }.class, Lock.ancestors.include?(MonitorMixin)
