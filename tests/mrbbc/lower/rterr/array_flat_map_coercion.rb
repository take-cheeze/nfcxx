class FlatCoercion
  def to_ary
    [1]
  end
end
[1].flat_map { FlatCoercion.new }
