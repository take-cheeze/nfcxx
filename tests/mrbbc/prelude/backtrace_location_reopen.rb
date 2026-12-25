# Thread::Backtrace::Location reopened
class Thread::Backtrace::Location
  def spot(ex) = [:spot, ex]
end
def f = caller_locations(1, 1).first
l = f
p l.spot(1), l.class, Thread::Backtrace::Location, Thread::Backtrace
