class Ctx
  NAMES = [:key_p, :enc]
  attr_accessor(*NAMES)
end
class Module
  def defi(type, n) = public_send("attr_#{type}", n)
end
c = Ctx.new
c.enc = 3
p c.enc
class Thorish
  def self.attr_accessor(*names)
    super
    (@all ||= []).concat(names)
  end
  attr_accessor :one
  p @all
end
