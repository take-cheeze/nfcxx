# The names of a constant mutated before the attr_accessor are not the literal ones: `name`, a builtin's name, was not counted as
# the program's, so defining it at run time is refused and never bound to the builtin (CRuby would define it).
class Meta
  FIELDS = [:about]
  FIELDS << :name
  attr_accessor(*FIELDS)
end
m = Meta.new
m.name = "x"
m.name
