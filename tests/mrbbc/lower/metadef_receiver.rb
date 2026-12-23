# private_class_method of an explicit receiver, a literal send of it and of module_function, and String names
module M
  def m; 1; end
  def n; 2; end
  def o; 3; end
  def q; 4; end
  module_function "q"
end
M.send(:module_function, :m)
M.__send__(:module_function, "n", :o)
class K
  def self.m; 1; end
  def self.n; 2; end
  def self.o; 3; end
  def self.call_m; m; end
end
class L < K; end
K.private_class_method(:m)
K.send(:private_class_method, "n")
L.private_class_method(:o)
y = "call" + "_m"
L.private_class_method(y)
e = begin
  M.send(:module_function, 3)
rescue TypeError => err
  err.message
end
[M.m, M.n, M.o, M.q, (K.m rescue :no), (K.n rescue :no), K.o, (L.o rescue :no), K.call_m, (L.call_m rescue :no), e]
