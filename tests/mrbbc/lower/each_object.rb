# ObjectSpace.each_object of a program class or module (MiniScheduler::Schedule, a Redis client's before_fork): the live
# instances, a subclass's and an extended object's included. The .want is CRuby's (sorted: the order is the heap's).
module Named; end
class Schedule
  attr_reader :queue
  def initialize(queue) = @queue = queue
end
class Daily < Schedule
  include Named
end
KEEP = [Schedule.new("a"), Schedule.new("b"), Daily.new("c")]
extra = Object.new
extra.extend(Named)
def queues(mod)
  out = []
  ObjectSpace.each_object(mod) { |s| out << s.queue }
  out.sort
end
def first_over(queue)
  ObjectSpace.each_object(Schedule) { |s| return s.queue if s.queue > queue }
  nil
end
# a program's own each_object is its own
class Pool
  def each_object(x) = yield(x * 2)
end
own = []
Pool.new.each_object(21) { |v| own << v }
counted = ObjectSpace.each_object(Named) { }
result = [queues(Schedule), queues(Daily), counted, ObjectSpace.each_object(Daily).to_a.map(&:queue),
          ObjectSpace.each_object(Schedule).count, first_over("b"), defined?(ObjectSpace), own]
result
