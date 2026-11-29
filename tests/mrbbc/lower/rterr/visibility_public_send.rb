class VisibilityPrivate
  private
  def value
    1
  end
end
VisibilityPrivate.new.public_send(:value)
