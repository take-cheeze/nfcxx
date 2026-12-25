# The line of a call is stored once along a path: each way a path can join, repeat or leave has a line of its own
def line = caller(1, 1)[0].split(":")[1].to_i

def fork(c)
  a = if c
    line
  else
    line
  end
  [a, line, c ? line : line, line].join(",")
end

def turns(n)
  out = [line]
  while n > 0
    out << line; out << line
    n -= 1
    next if n == 1
    out << line
  end
  out << line
end

def guarded(x)
  y = [line, line]
  begin
    y << line
    Integer(x)
    y << line
  rescue ArgumentError
    y << line
  end
  y << line
end

def one(x) = x ? [line, line] : line; def two(x) = (x && [line, line]) || [line]

puts fork(true), fork(false), turns(3).join(","), guarded("1").join(","), guarded("z").join(",")
puts [one(true), one(nil), two(true), two(false)].flatten.join(",")
