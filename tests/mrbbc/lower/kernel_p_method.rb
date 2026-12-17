# Kernel#p, Kernel#__method__, Kernel#__callee__, and class << self private/public/protected
class Other
  def p(x)
    [:other_p, x]
  end

  def private
    :other_private
  end
end

class Demo
  class << self
    private

    def secret
      [__method__, __callee__]
    end

    public

    def reveal
      secret
    end
  end

  def inside
    [__method__, 1.tap { return [__method__, __callee__] }]
  end
end

r = [
  p(),
  p(42),
  p(1, "hi"),
  Demo.reveal,
  Demo.new.inside,
  __method__,
  Other.new.p(9),
]
r
