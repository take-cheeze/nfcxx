# Shared entry: ARGV[0] names the probe method, ARGV[1] its argument (~ for nil). The probe runs inside the entry's ensure, so
# an error that escapes the probe still writes the clause trail before the program ends with the error's status (1).
name = ARGV[0]
arg = ARGV[1] == "~" ? nil : ARGV[1]
out = nil
begin
  out = Blk.rescued_in_block(arg) if name == "rescued_in_block"
  out = Blk.ensure_in_block(arg) if name == "ensure_in_block"
  out = Blk.returns_after_rescue(arg) if name == "returns_after_rescue"
  out = Blk.caught(arg) if name == "caught"
  out = Blk.return_in_block(arg) if name == "return_in_block"
  out = Blk.return_through_ensure(arg) if name == "return_through_ensure"
  out = Blk.nested_return(arg) if name == "nested_return"
  out = Blk.break_ensure(arg) if name == "break_ensure"
  out = Blk.break_rescue(arg) if name == "break_rescue"
  out = Blk.nested_return_rescue(arg) if name == "nested_return_rescue"
  out = Blk.raise_in_clause(arg) if name == "raise_in_clause"
  out = Blk.clause_return_overrides(arg) if name == "clause_return_overrides"
  out = Blk.reraise_in_block(arg) if name == "reraise_in_block"
  $log = $log + "m"
ensure
  $stdout.write((out.nil? ? "<nil>" : out.to_s) + "|" + $log)
end
0
