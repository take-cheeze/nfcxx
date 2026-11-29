class VisibilityNamed
  def value(n = 3)
    n * 2
  end
  alias saved value
  private :value, :saved
  def public_value
    value
  end
  public :saved
end
x = VisibilityNamed.new
[x.saved(5), x.__send__(:value), x.public_value]
