# a method define_method made checks its arguments as a method does (a lambda's arity)
class Point
  define_method(:move) { |dx| dx }
end
Point.new.move(1, 2)
