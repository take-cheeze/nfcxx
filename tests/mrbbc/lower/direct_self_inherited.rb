class Base
  def helper(k)
    k + 1
  end
end

class Child < Base
  def go(k)
    helper(k) * 2
  end
end

class Other < Base
  def go(k)
    helper(k) + 100
  end
end

Child.new.go(3) + Other.new.go(3)
