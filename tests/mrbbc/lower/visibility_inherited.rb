class VisibilityBase
  def value
    1
  end
end
class VisibilityMiddle < VisibilityBase
  def value
    super * 2
  end
end
class VisibilityChild < VisibilityMiddle
  private :value
end
[VisibilityBase.new.value, VisibilityMiddle.new.value, VisibilityChild.new.__send__(:value)]
