# A constant in the class << body of an object (not of self in a class body): refused, only a class's singleton class keeps
# constants.
o = Object.new
class << o
  LIMIT = 3
  def limit = 1
end
o.limit
