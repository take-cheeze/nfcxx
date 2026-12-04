# Production entry for lib/method_profiler.rb: the calls a production request makes with the profiler off.
def report(label, value)
  text = if value.is_a?(Hash)
    "{" + value.keys.map { |k| "#{k}: #{value[k].class}" }.join(", ") + "}"
  else
    value.inspect
  end
  puts "#{label}: #{text}"
end
report "ensure", MethodProfiler.ensure_discourse_instrumentation!
report "ensure again", MethodProfiler.ensure_discourse_instrumentation!
report "callback", MethodProfiler.instrumentation_callback
report "stop idle", MethodProfiler.stop
report "transfer idle", MethodProfiler.transfer
MethodProfiler.start
data = MethodProfiler.stop
report "stop", data
report "duration", data[:total_duration] >= 0.0
MethodProfiler.start
report "transfer", MethodProfiler.transfer
report "after transfer", MethodProfiler.stop
MethodProfiler.start({ sql: { duration: 1.5, calls: 2 }, __start: 0.0 })
moved = MethodProfiler.transfer
report "moved", moved
MethodProfiler.start(moved)
data = MethodProfiler.stop
report "resumed", data
report "sql", data[:sql]
MethodProfiler.start
MethodProfiler.clear
report "cleared", MethodProfiler.stop
MethodProfiler.register_instrumentation_callback(:cb)
report "callback set", MethodProfiler.instrumentation_callback
# The thread-local slot the profiler keeps, read directly and by a String key (interned, as CRuby's)
MethodProfiler.start({ net: { duration: 0.5, calls: 1 } })
report "slot", Thread.current[:_method_profiler]
report "string key", Thread.current["_method_profiler"].equal?(Thread.current[:_method_profiler])
report "same thread", Thread.current.equal?(Thread.current)
report "thread class", Thread.current.class
MethodProfiler.clear
a = Process.clock_gettime(Process::CLOCK_MONOTONIC)
b = Process.clock_gettime(Process::CLOCK_MONOTONIC)
report "monotonic", [a.class, b >= a]
report "gc stat", GC.stat[:heap_live_slots].is_a?(Integer)
# The debugging-only SQL logger needs Rails, which a closed world does not have
report "debug sql", (begin; MethodProfiler.output_sql_to_stderr!; rescue NameError => e; e.class; end)
0
