class StopIteration < IndexError
  attr_accessor :result
end
class IterationDone < StopIteration
end
def new_stop
  raise IterationDone, 'done'
rescue IterationDone => e
  e.result = ['kept', [1, 2]]
  raise e
end
def pass_ensure
  new_stop
ensure
  30.times { 'allocation' + ' pressure' }
end
def capture_stop
  pass_ensure
rescue IterationDone => e
  e
end
def object_rethrow(error)
  raise error
rescue IterationDone => e
  30.times { [] }
  raise e
end
def capture_again(error)
  object_rethrow(error)
rescue IterationDone => e
  e
end
def saved_error(error)
  begin
    raise error
  rescue ArgumentError
    :unmatched
  ensure
    30.times { {} }
  end
end
def capture_saved(error)
  saved_error(error)
rescue IterationDone => e
  e
end
first = capture_stop
second = capture_again(first)
third = capture_saved(second)
[first.equal?(second), second.equal?(third), third.result, third.message]
