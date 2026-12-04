class Op
  def two(a, b)
    a + b
  end
end

args = [:two, 1]
Op.new.__send__(*args)
