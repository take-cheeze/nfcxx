class Base
  def self.label(n)
    n * 5
  end
end

class Sub < Base
end

Sub.label(3)
