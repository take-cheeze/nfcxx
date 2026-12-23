class ClsExcError < StandardError; end
class ClsExcInit < StandardError
  attr_reader :code

  def initialize(code = 1)
    @code = code
    super("code #{code}")
  end
end
class ClsExcSub < ClsExcInit; end
class ClsExcOwn < StandardError
  def self.exception(*args) = [:own, args]
end

def cls_exc_raise
  raise ClsExcInit.exception(9)
rescue ClsExcInit => e
  [e.message, e.code]
end

a = ClsExcError.exception("q")
b = ClsExcError.exception
c = ClsExcSub.exception(5)
d = ClsExcSub.exception
r = [a.class, a.message, a.backtrace, b.class, b.message, ClsExcError.exception(nil).message,
 RuntimeError.exception("z").message, ArgumentError.exception.message, c.class, c.message, c.code, d.message, d.code,
 ClsExcOwn.exception("a"), cls_exc_raise, [ClsExcError, ClsExcSub, RuntimeError].map { |k| k.exception("z").message },
 a.exception("b").message, a.exception.equal?(a)]
r
