# An instance variable in `class << obj` of an object (not a class's `class << self`): the singleton class is not made, refused.
o = Object.new
class << o
  @x = 1
end
p o
