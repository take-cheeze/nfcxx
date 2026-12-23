# alias_method whose old name is built at run time (a String or a Symbol), or is a String literal, finds the def-only method.
class AmnK
  def amn_one; 1; end
  def amn_two; 2; end
  def amn_three; 3; end
  def amn_end; 0; end
  def self.copy(n); alias_method(:amn_c, n); end
  alias_method :amn_a, %w[amn_one].first
  %i[amn_two].each { |n| alias_method :amn_b, n.to_s.to_sym }
end
pre = %w[amn_].first
AmnK.copy(pre + "three")
AmnK.alias_method(:amn_d, (pre + "one").to_sym)
o = AmnK.new
[o.amn_a, o.amn_b, AmnK.new.amn_c, o.amn_d, o.amn_end]
