# Process.method(:clock_gettime) (timeout.rb's GET_TIME): a Method of the builtin, called with a clock id
t = Process.method(:clock_gettime)
a = t.call(Process::CLOCK_MONOTONIC)
b = t.call(Process::CLOCK_MONOTONIC)
[t.arity, a.is_a?(Float), b >= a, t.name, t.receiver == Process]
