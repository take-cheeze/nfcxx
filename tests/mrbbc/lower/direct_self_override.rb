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

class Sub < Child
  def helper(k)
    k + 10
  end
end

Child.new.go(3) + Sub.new.go(3)
