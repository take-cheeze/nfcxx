class StrPredNoMethod
  def fire(s)
    s.include?("x")
  end
end
StrPredNoMethod.new.fire(1)
