# Exception#cause (set by a raise in a rescue clause, in an ensure clause during an error, and in a method a rescue clause
# calls; raise ..., cause: x and cause: nil; a re-raise keeps it), set_backtrace (an Array of Strings, a String, nil),
# backtrace_locations and full_message (only properties that hold for CRuby's real locations and the runtime's stand-in)
class AppError < StandardError; end
def wrap
  yield
rescue => e
  raise AppError, "wrapped"
end
def helper = raise(ArgumentError, "inner")
r = []
begin
  begin
    raise "a"
  rescue => e
    raise "b"
  end
rescue => f
  r << f.message << f.cause.class << f.cause.message << f.cause.cause
end
begin
  wrap { helper }
rescue AppError => e
  r << e.cause.class << e.cause.message
end
begin
  begin
    raise "first"
  ensure
    begin
      raise TypeError, "second" if true
    rescue TypeError => t
      r << t.cause.message
    end
  end
rescue => e
  r << e.message << e.cause
end
begin
  begin
    raise "x"
  rescue => e
    raise "y", cause: nil
  end
rescue => e
  r << e.cause
end
other = (raise "o" rescue $!)
begin
  raise ArgumentError, "z", cause: other
rescue => e
  r << e.cause.equal?(other)
end
begin
  begin
    raise "p"
  rescue => e
    begin
      raise e
    rescue => g
      r << g.equal?(e) << g.cause
    end
  end
end
begin
  begin
    raise "keep"
  rescue => e
    raise RuntimeError, "outer"
  end
rescue => e
  begin
    raise e
  rescue => h
    r << h.cause.message
  end
end
begin
  raise "q"
rescue => e
  bt = e.backtrace
  r << e.set_backtrace(["x:1", "y:2"]) << e.backtrace
  r << e.set_backtrace("z") << e.backtrace << e.set_backtrace(nil) << e.backtrace
  l = e.backtrace_locations
  r << l.class << (l.size >= 1) << l.first.path.class << l.first.lineno.class << l.first.label.class
  e.set_backtrace(bt)
  fm = e.full_message
  r << fm.start_with?(bt.first) << fm.end_with?(": q (RuntimeError)\n") << fm.count("\n").positive?
end
r
