class InsError < StandardError; end
class InsSub < InsError; end
class InsToS < StandardError
  def to_s = "custom"
end
class InsEmpty < StandardError
  def to_s = ""
end
class InsMessage < StandardError
  def message = "mm"
end
class InsOwn < StandardError
  def inspect = "OWN"
end
module InsMod
  class In < StandardError; end
end
def ins_got
  yield
rescue StandardError => e
  e
end
e = InsError.new("m")
h = { a: e }
r = [InsError.new.inspect, InsError.new(nil).inspect, InsError.new("").inspect, InsError.new("a\nb").inspect, InsError.new("q\"uo\"te").inspect,
 InsError.new("tab\there").inspect, InsError.new(" ").inspect, InsSub.new("s").inspect, InsSub.new.inspect, InsToS.new("x").inspect,
 InsEmpty.new("x").inspect, InsMessage.new("x").inspect, InsOwn.new("x").inspect, InsMod::In.new("i").inspect, InsMod::In.new.inspect,
 RuntimeError.new("r").inspect, ArgumentError.new.inspect, e.inspect, "#{e.inspect}", [e].inspect, h.inspect.include?("#<InsError: m>"),
 [InsError.new, InsError.new(""), [InsOwn.new("o")]].inspect, ins_got { raise InsError, "raised" }.inspect, ins_got { raise InsError }.inspect,
 ins_got { Integer("z") }.inspect, ins_got { [].fetch(2) }.inspect, e.exception("n").inspect, KeyError.new("k").inspect,
 e.to_s, "#{e}", InsError.new("\n").inspect, InsError.new("a\\nb").inspect]
r
