# A block whose ensure-protected body breaks out of a while loop around the begin: the jump leaves the protected region,
# which an ensure clause does not allow (refused: the clause would not run on that jump).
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
