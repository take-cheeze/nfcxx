# module_function and private_class_method with a name built at run time find the def-only method.
module MfnM
  def mfn_one; 1; end
  def mfn_two; 2; end
  def mfn_end; 0; end
  %i[mfn_one].each { |n| module_function n.to_s.to_sym }
end
class MfnK
  def self.mfn_a; 3; end
  def self.mfn_b; 4; end
  def self.mfn_c; 5; end
  def self.mfn_end; 0; end
  def self.inner; mfn_a + mfn_b; end
  private_class_method(%w[mfn_a].first)
  %w[mfn_b].each { |n| private_class_method n.to_sym }
end
r = []
begin
  MfnM.mfn_two
rescue NoMethodError
  r << :two
end
begin
  MfnK.mfn_a
rescue NoMethodError
  r << :a
end
begin
  MfnK.mfn_b
rescue NoMethodError
  r << :b
end
[MfnM.mfn_one, r, MfnK.mfn_c, MfnK.inner, MfnK.mfn_end]
