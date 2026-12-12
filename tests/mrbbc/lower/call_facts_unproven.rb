# --call-facts: x is an argument that no m1 call proved, so the m2 send dispatches over both classes
class K
  def m1
    1
  end

  def m2
    2
  end
end

class J
  def m2
    3
  end
end

def run(x)
  x.m2
end

[run(K.new), run(J.new)]
