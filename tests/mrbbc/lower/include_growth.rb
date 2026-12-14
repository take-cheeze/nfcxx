module One
  def value
    1
  end
end

module Two
  def value
    2
  end
end

module Three
end

module Four
end

module Five
  def last
    5
  end
end

class Many
  include One
  include Two
  include Three
  include Four
  include Five
end

obj = Many.new
[obj.value, obj.last]
