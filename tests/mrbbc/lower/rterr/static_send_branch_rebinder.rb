# a self receiver's computed name that is one of two literals, one a rebinder: that branch is not bound, and the runtime refuses it
class StaticRebinder
  def m1
    1
  end

  def go(flag)
    self.send(flag ? :instance_eval : :m1)
  end
end

StaticRebinder.new.go(true)
