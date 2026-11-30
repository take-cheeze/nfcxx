def return_from_while(value)
  i = 0
  while i < 3
    return value if i == 1
    i += 1
  end
  :unreachable
end
def return_from_until
  i = 0
  until i == 4
    return i if i == 2
    i += 1
  end
  :unreachable
end
def nested_loop_return
  i = 0
  while i < 3
    j = 0
    while j < 3
      return [i, j] if i == 1 && j == 2
      j += 1
    end
    i += 1
  end
  :unreachable
end
def recursive_loop_return(n)
  while true
    return 0 if n == 0
    return recursive_loop_return(n - 1) + 1
  end
end
class MethodLoopReturn
  def value
    while true
      return "instance"
    end
  end
  def self.value
    while true
      return "singleton"
    end
  end
end
values = [nil, false, 0, "text"].map { |value| [return_from_while(value), :caller_continues] }
result = [values, return_from_until, nested_loop_return, recursive_loop_return(4), MethodLoopReturn.new.value, MethodLoopReturn.value]
result
