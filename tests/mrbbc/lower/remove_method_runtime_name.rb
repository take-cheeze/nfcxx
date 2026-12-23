# remove_method of a name built at run time finds the def-only method (a String or a Symbol; in a class body, a block, a
# class method and as a call on the class), and the superclass's method shows through.
class RmnP
  def rmn_one; 91; end
  def rmn_two; 92; end
  def rmn_three; 93; end
  def rmn_four; 94; end
  def rmn_end; 0; end
end
class RmnK < RmnP
  def rmn_one; 1; end
  def rmn_two; 2; end
  def rmn_three; 3; end
  def rmn_four; 4; end
  def rmn_five; 5; end
  def rmn_end; 0; end
  def both; rmn_one + rmn_five; end
  def self.drop(n); remove_method(n); end
  remove_method(%w[rmn_one].first)
  %w[rmn_two].each { |n| remove_method n.to_sym }
end
pre = %w[rmn_].first
RmnK.drop(pre + "three")
RmnK.remove_method((pre + "four").to_sym)
o = RmnK.new
gone = begin
  RmnK.remove_method(pre + "nope")
rescue NameError => e
  e.class
end
[o.rmn_one, RmnK.new.rmn_two, o.rmn_three, o.rmn_four, o.rmn_five, o.both, gone]
