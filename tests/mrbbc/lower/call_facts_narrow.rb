# --call-facts: x.m1 returned, so x is a K; the m2 send keeps K's arm only (J's m2 is off K's chain)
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
  x.m1
  x.m2
end

run(K.new)
