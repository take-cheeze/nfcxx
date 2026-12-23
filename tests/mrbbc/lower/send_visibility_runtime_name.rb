# private through a literal send whose method name is built at run time (the program's only visibility call): the method
# is found by its name and an explicit receiver's call of it is refused.
class SvrP
  def svr_a; :pa; end
end
class SvrK < SvrP
  def svr_a; :a; end
  def svr_b; :b; end
  def go; svr_a(); end
end
pre = %w[svr_].first
before = [SvrK.new.svr_a]
SvrK.send(:private, pre + "a")
after = begin
  SvrK.new.svr_a
rescue NoMethodError => e
  e.class
end
before + [after, SvrK.new.go, SvrK.new.svr_b, SvrP.new.svr_a]
