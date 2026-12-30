# A method whose ensure is in a branch that a call may skip (pg's Connection.new: `return yield conn` in a begin/ensure under
# `if block_given?`): the call that skips it returns its last expression, also right after a call whose body returned.
def pick(v, &blk)
  conn = v
  if blk
    begin
      return yield conn
    ensure
      conn.to_s
    end
  end
  conn
end

def skip_rescue(v, on)
  out = v
  if on
    begin
      return out + 100
    rescue
      out = -1
    ensure
      out.to_s
    end
  end
  out
end

# (each pair is two calls in a row at one stack depth: the second one's frame is where the first one's was)
a = pick(1) { |c| c + 10 }
b = pick(2)
c = pick(3) { |x| x * 2 }
d = pick(4)
e = skip_rescue(5, true)
f = skip_rescue(6, false)
[a, b, c, d, e, f]
