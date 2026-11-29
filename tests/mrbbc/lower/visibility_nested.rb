class VisibilityOuter
  private
  class Inner
    def value
      3
    end
  end
  def hidden
    4
  end
end
[VisibilityOuter::Inner.new.value, VisibilityOuter.new.__send__(:hidden)]
