class VisibilityMethodNamed
  def value
    7
  end
  def self.hide
    private :value
  end
end
[VisibilityMethodNamed.hide, VisibilityMethodNamed.new.__send__(:value)]
