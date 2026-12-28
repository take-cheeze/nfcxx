class Greeter
  def self.a
    b + 1
  end

  def self.b
    41
  end

  def self.via_block
    [1, 2].map { |x| b + x }
  end
end

module ModHelp
  def self.x
    y * 2
  end

  def self.y
    7
  end
end

class BaseSing
  def self.go
    tag
  end

  def self.tag
    "base"
  end
end

class SubSing < BaseSing
  def self.tag
    "sub"
  end
end

[Greeter.a, Greeter.via_block, ModHelp.x, BaseSing.go, SubSing.go]
