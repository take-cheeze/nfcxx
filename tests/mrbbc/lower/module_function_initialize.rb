# A module function named initialize is an ordinary public function of the module: only the instance method of that name
# is private (RPG Maker scripts set a module up with `Mod.initialize`).
module Registry
  module_function
  def initialize
    @@items = [3]
  end
  def items = @@items
end
Registry.initialize
class Holder
  def initialize = @v = 4
end
r = Registry.items[0]
begin
  Holder.new.initialize
rescue NoMethodError
  r += 100
end
r
