class StopIteration < IndexError
  attr_accessor :result
end
class IteratorDone < StopIteration
end

def catch_object(error)
  raise error
rescue StopIteration => caught
  [caught.equal?(error), caught.result, caught.message]
end

error = IteratorDone.new('done')
error.result = ['retained', 42]
20.times { [] }
[RuntimeError.new.message, RuntimeError.new(nil).message, catch_object(error)]
