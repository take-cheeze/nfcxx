# private, protected and public through a literal send, the program's only visibility calls: an explicit receiver's call
# of the method follows the new visibility, a self call still runs it.
class SvbP
  def svb_a; :pa; end
  def svb_b; :pb; end
end
class SvbK < SvbP
  def svb_a; :a; end
  def svb_b; :b; end
  def svb_c; :c; end
  def go; [svb_a(), svb_b(), svb_c()]; end
end
before = [SvbK.new.svb_a, SvbK.new.svb_b, SvbK.new.svb_c]
SvbK.send(:private, :svb_a)
SvbK.__send__(:protected, :svb_b)
SvbK.send(:private, :svb_c)
SvbK.send(:public, :svb_c)
a = begin
  SvbK.new.svb_a
rescue NoMethodError => e
  e.class
end
b = begin
  SvbK.new.svb_b
rescue NoMethodError => e
  e.class
end
before + [a, b, SvbK.new.svb_c, SvbK.new.go, SvbP.new.svb_a]
