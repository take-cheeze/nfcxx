# A break out of a while loop around a begin whose body breaks, in a block: the ensure clause runs before the loop is left (the
# block's ensure is held and taken at the clause's exit) and its effect is seen after the loop.
def f(x)
  r = 0
  [1].each do |v|
    i = 0
    while i < 3
      begin
        i = i + 1
        break if x
      ensure
        r = i
      end
    end
  end
  r
end
f(true)
