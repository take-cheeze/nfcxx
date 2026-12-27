# The value of an assignment to a variable outside the block, used where it stands: mrbc drops the MOVE that loads its
# register, so the reader got what was there before (nil, or the receiver). Compiled with --mruby41; the .want is CRuby's.
def join(a, b) = a ? a + b : b

def argument(xs)
  out = nil
  last = nil
  xs.each { |v| out = join(out, last = v) }
  [out, last]
end

def values(xs)
  a = nil
  b = nil
  c = 1
  d = nil
  [xs.map { |v| a = v }, xs.map { |v| [0, b = v] }, xs.map { |v| c &&= v }, xs.map { |v| d ||= v }, a, b, c, d]
end

def chain(xs)
  a = nil
  b = nil
  xs.each { |v| a = b = v }
  xs.map { |v| xs.map { |w| a = w } + [v] } + [a, b]
end

def condition(xs)
  seen = nil
  xs.select { |v| (seen = v) && seen }.size
end

def result = [argument([1, 2, 4]), values([5, 6]), chain([7, 8]), condition([nil, 1, false, 2])]
result
