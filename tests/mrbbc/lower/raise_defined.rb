class RaiseDefined
  def raise(msg)
    "caught #{msg}"
  end
end
RaiseDefined.new.raise "program"
