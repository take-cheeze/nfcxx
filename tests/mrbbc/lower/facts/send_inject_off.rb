# : a computed send (inject's sym) does not block ; m2 after it keeps K's receiver fact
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

def inject(x, sym)
  x.send(sym)
end

def run(x, sym)
  x.m1
  inject(x, sym)
  x.m2
end

run(K.new, :m1)
