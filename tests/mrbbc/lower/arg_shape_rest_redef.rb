# ARG_SHAPES negative: a rest method defined twice in the program has two numbers for its name, so its self call stays on
# dispatch and runs the later definition, as mruby does.
class ArgShapeRedef
  def pick(*r)
    r.size
  end

  def run
    [pick(1, 2), pick(4)].inspect
  end
end

class ArgShapeRedef
  def pick(*r)
    r.size * 100
  end
end

ArgShapeRedef.new.run
