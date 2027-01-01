module InitLeaf
  def initialize
    @v = 10
  end
  def val = @v
end

module InitMid
  include InitLeaf
end

class FromMod
  include InitMid
end

class CustomNew
  def self.new
    :custom
  end
end

class ShadowWrap
  Array = CustomNew
  def self.make
    Array.new
  end
end

[FromMod.new.val, CustomNew.new, ShadowWrap.make]
