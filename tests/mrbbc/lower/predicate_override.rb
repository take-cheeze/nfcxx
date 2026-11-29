class PredicateOverride
  def nil?
    7
  end
  def empty?
    8
  end
  def to_sym
    9
  end
  def intern
    10
  end
end
x = PredicateOverride.new
[x.nil?, x.empty?, x.to_sym, x.intern, nil.nil?, [].empty?, "a".to_sym]
