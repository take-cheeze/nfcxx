class Pet
  def name = "pet"
end
module Pathy
  def path_label
    [name, 1]
  end
end
class Zoo
  extend Pathy
end
module Pathy
  def own_name = name
end
[Pet.new.name, Zoo.path_label, Zoo.own_name]
