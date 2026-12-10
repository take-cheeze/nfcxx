# refused: the default random generator
class G
  def run(x) = puts(x)
end
R = rand(10)
G.new.run(1)
