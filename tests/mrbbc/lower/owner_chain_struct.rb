class StructSub < Struct.new(:a, :b)
  def new
    :struct_new
  end
  def hash
    999
  end
end

class CleanStruct
  def initialize(v)
    @v = v
  end
  def val
    @v
  end
  def check
    [self.class.new(42).val, hash.is_a?(Integer)]
  end
end

[StructSub.new(1, 2).a, StructSub.new(1, 2).b, CleanStruct.new(7).check]
