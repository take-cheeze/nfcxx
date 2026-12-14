# A class body's public defs and the private ones after them are one run of the def table: each row keeps its section's
# visibility, also when a later change cuts a row out of either part.
class Sec
  def a; 1; end
  def b; 2; end
  private
  def c; 3; end
  def d; 4; end
  public
  def e; c + d; end
  def call_b; b; end
end
class Sec
  private :b
  def d; 40; end
end
s = Sec.new
d = begin; s.d; rescue NoMethodError; :private_d; end
b = begin; s.b; rescue NoMethodError; :private_b; end
c = begin; s.c; rescue NoMethodError; :private_c; end
[s.a, s.e, s.call_b, c, d, b]
