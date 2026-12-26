# Strings evaluated in private constants (mrbbc_eval_scope.rb): one named in the class body, one that a method makes
class Outer
  LIMIT = 7
  module Hidden
  end
  private_constant :Hidden
  include Hidden

  def self.hidden = Hidden

  def self.generated
    @generated ||= begin
      mod = const_set(:Generated, Module.new)
      private_constant :Generated
      include mod
      mod
    end
  end
  hidden.class_eval('def one = LIMIT')
end
Outer.generated.module_eval('def two = 2')
p Outer.new.two, Outer.new.one
begin
  Outer::Hidden
rescue NameError => e
  p e.name
end
