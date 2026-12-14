# ARG_SHAPES negative: a splat whose length is not proven stays on dispatch and gives CRuby's values, for every length.
class ArgShapeSplat
  def count(*r)
    r.size
  end

  def relay(list)
    count(*list)
  end

  def run
    [relay([]), relay([1]), relay([1, 2, 3])].inspect
  end
end

ArgShapeSplat.new.run
