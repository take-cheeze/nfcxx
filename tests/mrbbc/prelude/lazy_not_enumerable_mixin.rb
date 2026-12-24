# The methods of a Lazy are its own: Enumerable in its ancestors does not make it a program class that includes Enumerable.
def m
  yield
rescue NoMethodError => e
  e.message
end
z = [1, 2, 3].lazy
p m { z.find { |y| y == 2 } }
p m { z.reject(&:nil?).first }
p m { z.map { |x| x * 2 }.first(2) }
p m { z.each_with_index.to_a }
