# private, public and protected with a name built at run time (a String or a Symbol) find the def-only method.
class VrnK
  def vrn_one; 1; end
  def vrn_two; 2; end
  def vrn_three; 3; end
  def vrn_four; 4; end
  def vrn_end; 0; end
  def peer(o); o.vrn_three; end
  def inner; vrn_one + vrn_two; end
  private
  def vrn_hid; 5; end
  def vrn_hend; 0; end
  public
  def self.hide(n); private(n); end
  private(%w[vrn_one].first)
  %w[vrn_two].each { |n| private n.to_sym }
  protected(%w[vrn_three].first)
  public(%w[vrn_hid].first.to_sym)
end
pre = %w[vrn_].first
VrnK.hide(pre + "four")
o = VrnK.new
r = []
begin
  o.vrn_one
rescue NoMethodError
  r << :one
end
begin
  VrnK.new.vrn_two
rescue NoMethodError
  r << :two
end
begin
  o.vrn_three
rescue NoMethodError
  r << :three
end
begin
  o.vrn_four
rescue NoMethodError
  r << :four
end
[r, o.peer(VrnK.new), o.inner, o.vrn_hid, o.vrn_end, o.respond_to?(:vrn_end)]
