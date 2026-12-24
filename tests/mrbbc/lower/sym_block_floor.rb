# &:floor, &:ceil and &:truncate, an alias of ceil, and floor, ceil and truncate by a run-time name with and without digits
class Integer
  alias up ceil
end
class Float
  alias up ceil
  alias down floor
end
d = "flo" + "or"
r = [[1.5, -2.5].map(&:floor), [1.5, -2.5].map(&:ceil), [3, 4].map(&:floor), [3].map(&:ceil), [2.7].map(&:truncate), [1, "a"].map(&:itself)]
r << 1.5.up << 1.5.down << 3.up
r << 1.8.send(d) << 1.8.public_send("ce" + "il") << 1.23.send("ce" + "il", 1) << 1.29.send(d, 1) << 129.send("trunc" + "ate", -1)
r << [2**70].map(&:floor)
r
