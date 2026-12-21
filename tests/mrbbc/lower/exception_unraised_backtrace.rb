# An exception made by new and not raised has no backtrace (nil, and nil locations); raising it gives one, a class raise has one, and
# set_backtrace's value is kept. The .want is CRuby's (the runtime kept a one-element stand-in Array for every exception).
class MyErr < StandardError; end
e = RuntimeError.new("x")
fresh = [e.backtrace, e.backtrace_locations, MyErr.new.backtrace, StandardError.new("q").backtrace&.size]
raised = begin
  raise e
rescue => r
  [r.equal?(e), r.backtrace.class, r.backtrace.empty?]
end
by_class = begin
  raise MyErr, "z"
rescue MyErr => c
  c.backtrace.class
end
e2 = RuntimeError.new("y")
e2.set_backtrace(["a:1"])
result = fresh + [raised, e.backtrace.class, by_class, e2.backtrace]
result
