# attr_accessor and attr_reader of a constant assigned a literal Symbol Array: the accessors are defined at run time, and the
# lowering counts the names as the program's, so `m.name` finds the accessor while a class's `name` stays Module's.
class Meta
  FIELDS = %i[name about label]
  attr_accessor(*FIELDS)

  SHOWN = %i[size]
  attr_reader(*SHOWN)

  def set(key, value) = public_send("#{key}=", value)
  def initialize = @size = 3
end

m = Meta.new
m.name = "a"
m.set(:about, "b")
m.label = "l"
result = [m.name, m.about, m.label, m.size, Meta.name, m.class.name, String.name, Meta.new.name, [m, Meta.new].map(&:name), [1, 2].size]
result
