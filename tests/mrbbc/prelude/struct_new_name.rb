# Struct.new with a class name: the class is a constant of Struct
class Element
  Description = Struct.new("ElementDescription", :name, :empty, :desc)

  def self.make = Description.new("br", true)
end
p Element.make, Element::Description.name, Element.make.empty
p Struct::ElementDescription.equal?(Element::Description), Struct::ElementDescription.members
p Struct.new("Keyed", :a, keyword_init: true).new(a: 1)
other = Class.new(Struct::Keyed) { def twice = a * 2 }
p other.new(a: 4).twice
p Struct.new("Nothing").new
begin
  Struct.new("lower", :a)
rescue NameError => e
  puts e.message
end
