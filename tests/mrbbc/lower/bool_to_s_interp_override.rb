class FalseClass
  def to_s
    "NO"
  end
end

class TrueClass
  def to_s
    "YES"
  end
end

["#{true}-#{false}-#{42}-#{"hi"}"]
