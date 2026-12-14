# A self receiver's computed name that is one of two literals on every path (flag ? :m1 : :m2): each branch is the direct
# self call of its name (the default; --no-direct-static-sends turns it off); a name a parameter may hold keeps the lookup (keep, the IR check in run.sh).
class StaticBranch
  def m1(x)
    x + 1
  end

  def m2(x)
    x * 10
  end

  def go(flag)
    self.send(flag ? :m1 : :m2, 4)
  end

  def keep(name)
    self.send(name, 4)
  end
end

o = StaticBranch.new
[o.go(true), o.go(false), o.keep(:m2)]
