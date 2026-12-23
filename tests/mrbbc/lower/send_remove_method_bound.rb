# remove_method through a literal send, the program's only change of a method table: the calls after it (an explicit
# receiver's and a self call) reach the superclass's method.
class SrbP
  def srb_m; :p; end
  def srb_n; :pn; end
end
class SrbK < SrbP
  def srb_m; :k; end
  def srb_n; :kn; end
  def go; srb_n(); end
end
before = [SrbK.new.srb_m, SrbK.new.go]
SrbK.send(:remove_method, :srb_m)
SrbK.__send__(:remove_method, :srb_n)
before + [SrbK.new.srb_m, SrbK.new.go]
