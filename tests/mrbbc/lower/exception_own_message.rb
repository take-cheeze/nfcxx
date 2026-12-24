# an exception class with its own message or to_s raised by its class, and a top-level method with the name of an exception's
class Own < StandardError
  def message
    "own " + super
  end
end
class Text < StandardError
  def to_s
    "text"
  end
end
def message
  5
end
def backtrace
  6
end
def caught
  yield
rescue StandardError => e
  [e.class.name, e.message, e.to_s, e.inspect]
end
e = RuntimeError.new("q")
[
  caught { raise Own }, caught { raise Own, "q" }, caught { raise Own.new("q") }, caught { raise Own.new("q"), "z" },
  caught { raise Text }, caught { raise Text, "q" }, caught { raise "plain" }, message, e.message, e.backtrace, backtrace,
  [e, Own.new("m")].map(&:message), e.send(:message)
]
