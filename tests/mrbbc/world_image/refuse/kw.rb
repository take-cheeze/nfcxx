# refused: keyword arguments
class G
  def run(x, k: 1) = puts(x + k)
end
G.new.run(1, k: 2)
