# refused: a MatchData
class G
  def run(x) = puts(x)
end
M = "abc".match(/b/)
G.new.run(1)
