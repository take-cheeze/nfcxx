# loop called bare in a class with a method_missing: Kernel's, not method_missing's
class Rel0; def loop(x) = 5; end
class Rel
  def method_missing(name, *a, &b) = name.to_s.start_with?("zz") ? [name, a] : super
  def respond_to_missing?(n, p = false) = false
  def go; i = 0; loop { i += 1; break if i > 3 }; i; end
end
p Rel.new.go, Rel.new.zz1(2)
begin; Rel.new.loop { }; rescue NoMethodError; p :no; end
