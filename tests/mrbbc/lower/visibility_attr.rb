class VisibilityAttr
  private
  attr_accessor :value
  public
  def initialize
    self.value = 4
  end
  def read
    value
  end
end
x = VisibilityAttr.new
[x.read, x.__send__(:value), x.respond_to?(:value)]
