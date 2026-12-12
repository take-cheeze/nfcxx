# --call-facts: m1 is defined in two classes, so no receiver is proved a K; both sends still dispatch
class K
  def m1
    1
  end

  def m2
    2
  end
end

class J
  def m1
    5
  end

  def m2
    6
  end
end

def run(x)
  x.m1
  x.m2
end

[run(K.new), run(J.new)]
