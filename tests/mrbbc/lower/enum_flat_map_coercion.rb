class FlatCoercion
  def to_ary
    [1]
  end
end
e = [1].flat_map
e.each { FlatCoercion.new }
