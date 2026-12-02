# Shared entry: ARGV[0] names the probe, ARGV[1] selects the argument: a is 7, anything else -3. The result is written.
name = ARGV[0]
arg = ARGV[1] == "a" ? 7 : -3
out = nil
out = Cfg.make(arg) if name == "make"
out = Cfg.twice(arg) if name == "twice"
out = Cfg.early(arg) if name == "early"
out = Cfg.new.inst(arg) if name == "inst"
$stdout.write(out.to_s)
0
