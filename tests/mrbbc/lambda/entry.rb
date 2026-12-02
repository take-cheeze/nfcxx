# Shared entry: ARGV[0] names the probe. The result is written (an uncaught error ends the program with status 1).
name = ARGV[0]
out = nil
out = Lam.plain if name == "plain"
out = Lam.noargs if name == "noargs"
out = Lam.ret if name == "ret"
out = Lam.strict if name == "strict"
out = Lam.rescued_arity if name == "rescued_arity"
$stdout.write(out.to_s)
0
