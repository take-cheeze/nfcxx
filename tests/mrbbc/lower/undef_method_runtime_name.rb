# undef_method of a name built at run time finds the def-only method, and hides the superclass's too.
class UmnP
  def umn_one; 91; end
  def umn_two; 92; end
  def umn_end; 0; end
end
class UmnK < UmnP
  def umn_one; 1; end
  def umn_two; 2; end
  def umn_three; 3; end
  def umn_end; 0; end
  def self.drop(n); undef_method(n); end
  undef_method(%w[umn_one].first)
end
pre = %w[umn_].first
UmnK.drop((pre + "two").to_sym)
UmnK.undef_method(pre + "three")
o = UmnK.new
r = []
begin
  o.umn_one
rescue NoMethodError
  r << :one
end
begin
  UmnK.new.umn_two
rescue NoMethodError
  r << :two
end
begin
  o.umn_three
rescue NoMethodError
  r << :three
end
[r, o.umn_end, UmnP.new.umn_one]
