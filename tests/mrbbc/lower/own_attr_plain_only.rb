# A plain class's own method named attr_reader answers its instances only: the program's accessors stay the bound ones.
class Ref
  def attr_reader(name) = "reader:#{name}"
end
class Box
  attr_writer :w, :h
  attr_reader :w
end
b = Box.new
b.w = 3
[b.w, Ref.new.attr_reader(:q)]
