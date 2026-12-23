# A self call of a method the class undefined (undef, undef_method, in the class and in a singleton class) is a
# NoMethodError, with and without arguments; the superclass's method is untouched.
class UscP
  def usc_a; :pa; end
  def usc_b(x); x; end
end
class UscK < UscP
  def usc_a; :a; end
  def usc_b(x); x + 1; end
  def usc_c; :c; end
  def go_a; usc_a(); end
  def go_b; usc_b(1); end
  def go_c; usc_c(); end
  def self.usc_s; :s; end
  def self.go_s; usc_s(); end
end
class UscK
  undef usc_a
  undef_method :usc_b
  class << self
    undef_method :usc_s
  end
end
UscK.undef_method(:usc_c)
o = Object.new
def o.usc_t; :t; end
def o.go_t; usc_t(); end
class << o
  undef usc_t
end
r = [-> { UscK.new.go_a }, -> { UscK.new.go_b }, -> { UscK.new.go_c }, -> { UscK.go_s }, -> { o.go_t }].map do |f|
  begin
    f.call
  rescue NoMethodError => e
    e.class
  end
end
r + [UscP.new.usc_a, UscP.new.usc_b(5)]
