# remove_instance_variable of one that is not set (CRuby's NameError)
class A
  def go = remove_instance_variable(:@zz)
end
A.new.go
