class StrPredDefined
  def include?(x)
    "custom #{x}"
  end
end
["abc".include?("b"), StrPredDefined.new.include?(1)]
