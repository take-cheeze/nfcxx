class RaiseYours
  def initialize(msg)
    @msg = msg
  end
end
raise RaiseYours, "bad"
