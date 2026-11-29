class VisibilityPrivate
  private
  attr_accessor :value
  private :value=
end
VisibilityPrivate.new.value = 1
