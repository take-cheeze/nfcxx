class VisibilityDefault
  private
  def secret
    7
  end
  public
  def read
    secret + self.secret
  end
  protected
  def guarded
    9
  end
  public
  def read_guarded
    guarded
  end
end
x = VisibilityDefault.new
[x.read, x.read_guarded, x.__send__(:secret), x.respond_to?(:secret), x.respond_to?(:secret, true)]
