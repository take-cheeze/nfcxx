# alias_method through a literal send, the program's only alias: a call of the new name runs the aliased method, where the
# superclass has a method of that name too and where no def has it.
class SabP
  def sab_m; :p; end
  def sab_n; :pn; end
end
class SabK < SabP
  def sab_m; :k; end
  def go; sab_n(); end
end
before = [SabK.new.sab_n, SabK.new.go]
SabK.send(:alias_method, :sab_n, :sab_m)
SabK.__send__(:alias_method, :sab_fresh, :sab_m)
before + [SabK.new.sab_n, SabK.new.go, SabP.new.sab_n, SabK.new.sab_fresh]
