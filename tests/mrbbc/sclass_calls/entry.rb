# Shared entry: ARGV[0] names the probe, ARGV[1] selects the argument: a is 7, anything else -3. The result is written.
# The private probes (hidden, secret, obj_pv) call a private method from outside: an uncaught NoMethodError, so the
# program writes nothing and exits 1, as CRuby's does. They are not rescued: a rescue does not catch that error in the
# lowering yet, for an ordinary class's private method too (the runner's note).
name = ARGV[0]
arg = ARGV[1] == "a" ? 7 : -3
out = nil
if name == "level"
  Cfg.level = arg
  out = Cfg.level
elsif name == "name_of"
  out = Cfg.name_of.inspect
elsif name == "tag"
  Cfg.tag = arg
  out = Cfg.tag_value
elsif name == "pair"
  Cfg.a = arg
  Cfg.b = arg + 1
  out = Cfg.pair
elsif name == "shown"
  out = Cfg.shown
elsif name == "hidden"
  out = Cfg.hidden
elsif name == "secret"
  Cfg.store(arg)
  out = Cfg.peek
elsif name == "secret_reader"
  out = Cfg.secret
elsif name == "sub"
  Sub.level = arg
  out = [Sub.level, Cfg.level].inspect
elsif name == "redef"
  out = Redef.v
elsif name == "obj_q"
  obj.q = arg
  out = obj.q
elsif name == "obj_pub"
  out = obj.pub
elsif name == "obj_pv"
  out = obj.pv
elsif name == "leak"
  out = Leak.new.inst
end
$stdout.write(out.to_s)
0
