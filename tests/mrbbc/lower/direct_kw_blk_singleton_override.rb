class BaseKw
  def initialize(a:)
    @v = a
  end
  def val = @v
end

class SubKw < BaseKw
  def initialize(a:, b:)
    @v = a * 10 + b
  end
end

class DynMod
  def self.pick(cls)
    cls.new(a: 4, b: 5).val
  end
end

err = begin
  BaseKw.new(a: 1, b: 2)
rescue ArgumentError
  :unknown_kw
end

[BaseKw.new(a: 3).val, SubKw.new(a: 4, b: 5).val, DynMod.pick(SubKw), err]
