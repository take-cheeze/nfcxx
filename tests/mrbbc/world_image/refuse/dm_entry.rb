# refused: not a method a def made
class G
  define_method(:run) { |x| puts(x) }
end
G.new.run(1)
