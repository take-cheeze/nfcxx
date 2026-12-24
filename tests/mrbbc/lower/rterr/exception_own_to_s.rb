# an uncaught exception prints the program's to_s of its class
class Own < StandardError
  def to_s
    "own text"
  end
end
raise Own, "q"
