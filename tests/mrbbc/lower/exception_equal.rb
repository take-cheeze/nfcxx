class EqError < StandardError; end
class EqSubError < EqError; end
class EqOwnError < StandardError
  def ==(other) = other == 7
end

def eq_raised(message)
  raise EqError, message
rescue EqError => e
  e
end

e = EqError.new("m")
bt1 = EqError.new("m")
bt1.set_backtrace(["x:1"])
bt2 = EqError.new("m")
bt2.set_backtrace(["x:1"])
bt3 = EqError.new("m")
bt3.set_backtrace(["x:2"])
r = [EqError.new("m") == EqError.new("m"), EqError.new("m") == EqError.new("n"), EqError.new("m") == RuntimeError.new("m"),
 EqError.new("m") == EqSubError.new("m"), EqSubError.new("m") == EqError.new("m"), e == 1, e == "m", e == nil, e == e,
 EqError.new("m") != EqError.new("m"), EqError.new("m") != EqError.new("n"), EqError.new == EqError.new(nil),
 EqOwnError.new("a") == 7, EqOwnError.new("a") == EqError.new("a"),
 EqError.new("m").eql?(EqError.new("m")), EqError.new("m").equal?(EqError.new("m")), e.eql?(e),
 bt1 == bt2, bt1 == bt3, bt1 == e, eq_raised("m") == e, eq_raised("m") == eq_raised("n"),
 [EqError.new("a"), EqError.new("b")].index(EqError.new("b")), [EqError.new("m")] == [EqError.new("m")],
 e.exception("b") == EqError.new("b"), ArgumentError.new("q") == ArgumentError.new("q")]
r
