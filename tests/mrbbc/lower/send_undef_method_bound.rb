# undef_method through a literal send, the program's only change of a method table: the calls after it (an explicit
# receiver's and a self call, with and without arguments) are a NoMethodError, the superclass's method untouched.
class SubP
  def sub_m; :p; end
  def sub_n(a); a; end
end
class SubK < SubP
  def sub_m; :k; end
  def sub_n(a); a + 1; end
  def go; sub_m(); end
  def go_n; sub_n(1); end
end
before = [SubK.new.sub_m, SubK.new.go, SubK.new.go_n]
SubK.send(:undef_method, :sub_m)
SubK.public_send(:undef_method, :sub_n)
m = begin
  SubK.new.sub_m
rescue NoMethodError => e
  e.class
end
n = begin
  SubK.new.sub_n(1)
rescue NoMethodError => e
  e.class
end
go = begin
  SubK.new.go
rescue NoMethodError => e
  e.class
end
go_n = begin
  SubK.new.go_n
rescue NoMethodError => e
  e.class
end
before + [m, n, go, go_n, SubP.new.sub_m, SubP.new.sub_n(5)]
