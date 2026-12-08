class BaseM
  def pub_a; end
  private
  def priv_a; end
  def priv_overridden; end
end
class SubM < BaseM
  def pub_b; end
  def priv_overridden; end
  private
  def priv_b; end
end
a = [1]
a.append(2, 3)
p0 = [1, 2].product
p1 = [1, 2].product(["a", "b"])
p2 = [1, 2].product([3], [4, 5])
p3 = [1, 2].product([])
t = Time.utc(2026, 1, 2, 3, 4, 5)
[
  a,
  p0, p1, p2, p3,
  SubM.private_instance_methods(false),
  SubM.private_instance_methods(true) & [:priv_b, :priv_a, :priv_overridden, :pub_a, :pub_b],
  t.respond_to?(:to_time),
  t.to_time == t
]
