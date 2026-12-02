# Shared entry (the body ends in a plain statement: a conditional at its end jumps to the ensure clause, which ensure alone
# does not lower): ARGV[0] names the probe method, ARGV[1] its argument (~ for nil). The entry's own ensure writes the result and the
# clause trail, so an error that propagates still shows the trail; the program then ends with the uncaught error's status (1).
name = ARGV[0]
arg = ARGV[1] == "~" ? nil : ARGV[1]
out = nil
begin
  $log = $log + "m"
  out = EnR.rescued(arg) if name == "rescued"
  out = EnR.unmatched(arg) if name == "unmatched"
  out = EnR.rescue_raises(arg) if name == "rescue_raises"
  out = EnR.ret_body(arg) if name == "ret_body"
  out = EnR.ret_rescue(arg) if name == "ret_rescue"
  out = EnR.swallow(arg) if name == "swallow"
  out = EnR.multi(arg) if name == "multi"
  out = EnR.two_clauses(arg) if name == "two_clauses"
  out = EnR.missing_class(arg) if name == "missing_class"
  out = EnR.bare(arg) if name == "bare"
  out = EnR.nested_if(arg) if name == "nested_if"
  out = EnR.normal(arg) if name == "normal"
  $log = $log + ""
ensure
  $stdout.write((out.nil? ? "<nil>" : out) + "|" + $log)
end
0
