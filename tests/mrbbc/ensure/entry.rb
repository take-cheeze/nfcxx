# Shared entry: ARGV[0] names the probe method, ARGV[1] its argument (~ for nil). The result and the clause trail are
# written, or the program ends with the uncaught error's status (1).
name = ARGV[0]
arg = ARGV[1] == "~" ? nil : ARGV[1]
out = nil
out = Ens.body_value(arg) if name == "body_value"
out = Ens.ret_in_body(arg) if name == "ret_in_body"
out = Ens.raise_in_body(arg) if name == "raise_in_body"
out = Ens.clause_return(arg) if name == "clause_return"
out = Ens.caught(arg) if name == "caught"
begin
  $log = $log + "m"
ensure
  $stdout.write((out.nil? ? "<nil>" : out) + "|" + $log)
end
0
