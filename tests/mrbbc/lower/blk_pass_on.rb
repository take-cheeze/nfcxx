# A method's block parameter passed on: h(&b) with self as the receiver (SSENDB) and with an explicit receiver (SENDB), and
# b.call with no arguments (a yield of the block) in the callee.
class T
  def h(&c)
    c.call * 2
  end

  def via(&b)
    h(&b)
  end

  def via2(t, &b)
    t.h(&b)
  end
end

def h2(&c)
  c.call + 1
end

def g(&b)
  h2(&b)
end

[T.new.via { 5 }, T.new.via2(T.new) { 7 }, g { 41 }]
