class VisibilityFrozen
  def value
    1
  end
end
VisibilityFrozen.freeze
class VisibilityFrozen
  private :value
end
[VisibilityFrozen.frozen?, VisibilityFrozen.new.__send__(:value)]
