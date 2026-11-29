class PredicateValue
  def check
    nil?
  end
end
[nil.nil?, false.nil?, true.nil?, 0.nil?, "".nil?, [].nil?, {}.nil?, :nil.nil?, PredicateValue.new.check, nil?]
