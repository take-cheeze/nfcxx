# A subclass defines the method with define_method: the superclass's self call must reach the block.
class DirectDmBase
  def v
    1
  end

  def w
    v + 1
  end
end

class DirectDmSub < DirectDmBase
  define_method(:v) { 50 }
end

[DirectDmBase.new.w, DirectDmSub.new.w]
