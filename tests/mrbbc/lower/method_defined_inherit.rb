# method_defined?(name, false) and the visibility forms with the inherit flag (ActiveSupport: `IPAddr.method_defined?(:as_json, false)`)
class Base
  def shared = 1
end
class Kid < Base
  def own = 2
  private def hidden = 3
end
[Kid.method_defined?(:own, false), Kid.method_defined?(:shared, false), Kid.method_defined?(:shared, true), Kid.method_defined?(:shared),
 Kid.private_method_defined?(:hidden, false), Kid.private_method_defined?(:shared, false), Kid.public_method_defined?(:own, false)]
