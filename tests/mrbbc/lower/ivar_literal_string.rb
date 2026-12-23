# the same calls with literal String names only (looks_up_any_ivar's literals)
class A
  def initialize; @foo = 3; @zed = 4; end
  def zed = @zed
end
a = A.new
a.instance_variable_set("@foo", 5)
[a.instance_variable_get("@foo"), a.instance_variable_defined?("@zed"), a.remove_instance_variable("@zed"), a.zed, a.instance_variable_get("@none")]
