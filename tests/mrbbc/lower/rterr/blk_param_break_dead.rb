# A method's block parameter kept in an instance variable and called after the method that made the block returned: the
# block's break has no call to leave (LocalJumpError).
class Holder
  def keep(&b)
    @b = b
    self
  end

  def run
    @b.call
  end
end

def mk
  Holder.new.keep { break 2 }
end

mk.run
