# An exception raised or made without a message: its message and to_s are the class's name (raise Klass, raise Klass, nil,
# Klass.new), and a bare raise outside a rescue gives RuntimeError with an empty message.
def f; raise ArgumentError; end
begin; f; rescue ArgumentError => e; puts e.message; puts e.to_s; end
begin; raise ArgumentError; rescue => e; puts e.message; end
begin; raise ArgumentError, nil; rescue => e; puts e.message; end
begin; raise ArgumentError.new; rescue => e; puts e.message; end
e = RuntimeError.new; puts e.message
begin; raise TypeError, "x"; rescue => e; puts e.message; end
begin; raise; rescue => e; puts e.message.size; end
puts "#{ArgumentError.new}|#{ArgumentError.new('z')}"
