class A
  def hi = 1
end
a = A.new
n = :hi
m = "zork"
[a.respond_to?(n), a.respond_to?(m), A.new.respond_to?(:hi), a.respond_to?(:nope), 1.respond_to?(m)]
