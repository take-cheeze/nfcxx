module M
  def hi = 1
end
class C; end
def mix(c, name) = c.send(name, M)
mix(C, :include)
