class StrPredSelf
  def check(s)
    s.include?("b")
  end
  def naked(s)
    s.include?(s)
  end
end
[StrPredSelf.new.check("abc"), StrPredSelf.new.naked("x")]
