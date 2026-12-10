# Lambdas made in a loop whose last Proc is dead when the site runs again (clo_reuse_sites): the site remakes it in place.
# The Proc stays right through a call after the loop and arity; a Proc that is stored, compared,
# asked for its object_id, passed, returned or read by a nested block keeps its own object.
def run(k, n)
  t = 0
  i = 0
  while i < n
    f = ->(x) { x * k + i }
    t += f.(i) + f.call(1)
    i += 1
  end
  [t, f.(100), f.arity]
end
# a strict lambda (no read of the frame) and one with a rest and an optional parameter
def strict(n)
  t = 0
  n.times do |j|
    g = ->(a, b = 2, *r) { a + b + r.size }
    t += g.(j) + g.(j, 1, 9, 9)
  end
  t
end
def strict_loop(n)
  t = 0
  i = 0
  while i < n
    g = ->(a) { a * 2 }
    t += g.(i)
    i += 1
  end
  [t, g.arity]
end
# kept: in an array, by identity, by object_id, passed, returned, and read by a block
def kept(n)
  out = []
  ids = []
  i = 0
  while i < n
    f = ->(x) { x + i }
    out << f
    i += 1
  end
  same = nil
  i = 0
  while i < 3
    h = ->(x) { x }
    same = same.nil? ? h : (same.equal?(h) ? :same : :differ)
    i += 1
  end
  i = 0
  while i < 3
    q = -> { i }
    ids << [q.object_id, q]  # (the Proc kept, so its id is not a dead one's again)
    i += 1
  end
  [out.map { |f| f.(10) }, same, ids.map { |e| e[0] }.uniq.size]
end
def apply(f, x) = f.(x)
def passed(n)
  t = 0
  i = 0
  while i < n
    f = ->(x) { x * 3 }
    t += apply(f, i)
    i += 1
  end
  t
end
def returned(n)
  f = nil
  i = 0
  while i < n
    f = ->(x) { x - i }
    i += 1
  end
  f
end
def recursive(n)
  t = 0
  i = 0
  while i < n
    fact = ->(x) { x <= 1 ? 1 : x * fact.(x - 1) }
    t += fact.(i)
    i += 1
  end
  t
end
# a lambda whose body raises, rescued in the loop
def raising(n)
  t = 0
  i = 0
  while i < n
    f = ->(x) { raise ArgumentError, "odd" if x.odd?; x }
    t += begin
      f.(i)
    rescue ArgumentError
      100
    end
    i += 1
  end
  t
end
# the main program
s = 0
i = 0
while i < 5
  m = ->(x, y) { x * y + s }
  s = m.(i, 2)
  i += 1
end
[run(3, 10), strict(5), strict_loop(4), kept(3), passed(4), returned(3).(10), recursive(6), raising(4), s]
