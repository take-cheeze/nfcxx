# instance_variables of self, of an object, of a class (its class variables left out) and of values with none, in the order
# they were first set (CRuby's order: the .want)
class W; def update; $n += 1; end; end
class S
  def initialize; @a = W.new; @b = 3; @c = W.new; end
  def upd
    instance_variables.each do |v|
      iv = instance_variable_get(v)
      iv.update if iv.is_a?(W)
    end
  end
  def names = instance_variables
end
class K
  @@cv = 1
  @x = 2
  def self.names = instance_variables
end
$n = 0
S.new.upd
[$n, S.new.names, S.new.instance_variables, K.names, 5.instance_variables, Object.new.instance_variables]
