class VisibilityBlockNamed
  def value
    7
  end
  [1].each { private :value }
  def another
    8
  end
end
[VisibilityBlockNamed.new.__send__(:value), VisibilityBlockNamed.new.another]
