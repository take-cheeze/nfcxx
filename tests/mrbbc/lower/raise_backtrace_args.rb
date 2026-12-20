class E1 < StandardError; end
def t
  yield
rescue StandardError => e
  [e.class, e.message]
end
bt = ["a:1", "b:2"]
args = [E1, "splat"]
[t { raise E1, "one", bt }, t { raise E1, "two", "x:1" }, t { raise E1, "three", nil },
 t { raise E1, "bad", 5 }, t { raise(*args) }, t { raise(*args, bt) }, t { raise(*["plain"]) }]
