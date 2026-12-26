# source_location of a core method is nil; a program's own method called source_location still runs
p Set.instance_method(:initialize).source_location, [1].method(:[]).source_location
class Loc
  def source_location = ["a.rb", 1]
end
p Loc.new.source_location
begin
  5.source_location
rescue NoMethodError => e
  p e.class
end
