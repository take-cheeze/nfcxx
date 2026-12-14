# A method added by reopening the class later in the main body does not
# exist at an earlier call: the call raises, it is not bound to the later def.
class ReopenOrder
  def a
    1
  end
end

early =
  begin
    ReopenOrder.new.b
  rescue NoMethodError
    :raised
  end

class ReopenOrder
  def b
    2
  end
end

[early, ReopenOrder.new.a, ReopenOrder.new.b]
