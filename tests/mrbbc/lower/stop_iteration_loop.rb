class StopIteration < IndexError
  attr_accessor :result
end
class IterationDone < StopIteration
end
def stop_with(result)
  raise IterationDone, 'done'
rescue IterationDone => e
  e.result = result
  raise e
ensure
  30.times { {} }
end
plain = loop { raise StopIteration, 'done' }
seen = []
answer = loop do
  seen << seen.size
  next if seen.size < 3
  stop_with(['finished', seen])
end
broken = loop { break ['break', 42] }
def return_from_loop
  loop { return ['return', 43] }
  :unreached
end
def escaped_error
  loop { raise ArgumentError, 'escaped' }
rescue ArgumentError => e
  e.message
end
[plain, answer, broken, return_from_loop, escaped_error]
