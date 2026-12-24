# an uncaught exception prints the program's message of its class
class Own < StandardError
  def message
    "own text"
  end
end
raise Own, "q"
