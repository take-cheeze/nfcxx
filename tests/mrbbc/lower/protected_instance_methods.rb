# Module#protected_instance_methods (delegate.rb's DelegateClass reads it of the class it delegates to): a program class's
# protected methods, its own or inherited, in definition order; a core class has none (CRuby's run).
class Base
  def open_a = 1
  protected def guard_a = 2
  private def hidden_a = 3
end
class Derived < Base
  def open_b = 4
  protected
  def guard_b = 5
  def guard_c = 6
  public
  def open_c = 7
end
module Shielded
  protected def shield = 8
end
class Wrapped
  include Shielded
  protected def own = 9
end
r = [Base.protected_instance_methods, Derived.protected_instance_methods.sort, Derived.protected_instance_methods(false).sort]
r << Derived.public_instance_methods(false).sort << Derived.private_instance_methods(false)
r << Wrapped.protected_instance_methods.sort << Shielded.protected_instance_methods << Integer.protected_instance_methods
r << Time.protected_instance_methods << Object.protected_instance_methods
r
