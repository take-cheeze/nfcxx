class StopIteration < IndexError
  attr_accessor :result
end
def rethrow(error)
  raise error
rescue StopIteration
  30.times { [] }
  raise
end
def capture(error)
  rethrow(error)
rescue StopIteration => e
  e
end
def make_error
  raise StopIteration, 'done'
rescue StopIteration => e
  e.result = [1, 2]
  e
end
original = make_error
again = capture(original)
[again.equal?(original), again.result, again.message]
