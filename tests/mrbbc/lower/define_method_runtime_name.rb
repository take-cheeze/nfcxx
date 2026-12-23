# define_method of a name built at run time replaces the def-only method of that name (a String or a Symbol; in a class
# body, a class method, as a call on the class and by a literal send).
class DmnP
  def dmn_five; 95; end
  def dmn_end; 0; end
end
class DmnK < DmnP
  def dmn_one; 1; end
  def dmn_two; 2; end
  def dmn_three; 3; end
  def dmn_four; 4; end
  def dmn_keep; 6; end
  def dmn_end; 0; end
  def sum; dmn_one + dmn_keep; end
  def self.make(n); define_method(n) { |a = 2| 30 * a }; end
  define_method(%w[dmn_one].first) { 10 }
  %w[dmn_two dmn_five].each { |n| define_method(n.to_sym) { 20 } }
end
pre = %w[dmn_].first
DmnK.make(pre + "three")
DmnK.send(:define_method, pre + "four") { 40 }
o = DmnK.new
[o.dmn_one, DmnK.new.dmn_two, o.dmn_three, o.dmn_three(3), o.dmn_four, o.dmn_five, DmnP.new.dmn_five, o.dmn_keep, o.sum]
