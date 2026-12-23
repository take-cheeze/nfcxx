class CxTwo < StandardError
  attr_reader :a, :b

  def initialize(a, b)
    @a = a
    @b = b
    super("#{a}-#{b}")
  end
end

class CxOpt < StandardError
  def initialize(a = 1, b = 2, c = 3)
    super("#{a}#{b}#{c}")
  end
end

class CxPlain < StandardError; end

def cx_seen
  yield
rescue ArgumentError => e
  [e.class, e.message]
end

t = CxTwo.exception(1, 2)
pl = CxPlain.new("p")
r = [t.class, t.message, t.a, t.b, CxOpt.exception.message, CxOpt.exception(7).message, CxOpt.exception(7, 8).message,
 CxOpt.exception(7, 8, 9).message, cx_seen { CxTwo.exception(1) }, cx_seen { CxTwo.exception(1, 2, 3) },
 cx_seen { CxPlain.exception(1, 2) }, cx_seen { pl.exception(1, 2) }, cx_seen { pl.exception("a", "b", "c") },
 pl.exception("z").message,
 cx_seen { ArgumentError.exception("x", "y") }, CxPlain.exception("m").message, CxTwo.exception(3, 4) == CxTwo.new(3, 4)]
r
