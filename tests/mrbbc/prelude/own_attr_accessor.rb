class Conf
  def self.attr_accessor(*names)
    (@seen ||= []).concat(names)
    names.each { |n| define_method(n) { "conf #{n}" } }
    nil
  end
  def self.seen = @seen
  attr_accessor :one, :two
end
module Coerce
  def attr_accessor(name, type: nil)
    super(name)
    (@types ||= {})[name] = type
  end
  def types = @types
end
class Typed
  extend Coerce
  attr_accessor :aa, type: Integer
  attr_accessor :bb
end
class Plain
  attr_accessor :one
end
c = Conf.new
p Conf.seen, c.one, c.two, c.respond_to?(:one=)
t = Typed.new
t.aa = 5
t.bb = 6
p t.aa, t.bb, Typed.types
q = Plain.new
q.one = 9
p q.one
