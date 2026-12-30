# : in a program with type flow, `method` of a computed name that is a guarded one (instance_variable_set, whose stores
# the flow reads where they are spelled) is refused where the Method is made
class H
  def initialize = @k = 2
  def twice = @k * 2
  def pick(n) = method(n)
end
h = H.new
h.pick(("instance_variable" + "_set").to_sym).call(:@k, 1.5)
p h.twice
