# Live roots (docs/notes/mrbbc-pathb.md): the lowering stores nil into registers that are dead, so a collection does not keep
# their objects. Every value read after an allocation must survive it; run with MRBBC_GC_THRESHOLD=1 too.
def build(n, tag)
  a = []
  i = 0
  while i < n
    a << "#{tag}#{i}"
    i += 1
  end
  a
end

# locals that die in straight-line code, before the next allocation
def straight
  t = 0
  a = build(30, "a")
  t += a.size
  b = build(30, "b")
  t += b.size
  c = build(30, "c")
  [t, c[29], b.size]
end

# a local dead in a loop, one live across it, and the loop's temporaries
def loops(n)
  dead = build(20, "d")
  keep = build(5, "k")
  s = dead.size
  i = 0
  out = []
  while i < n
    j = 0
    row = []
    while j < 3
      row << "#{keep[j]}:#{i}:#{j}"
      j += 1
    end
    out << row.join(",") if i.even?
    i += 1
  end
  [s, out.size, out.last, keep.join]
end

# optional parameters (the entries ENTER jumps to) and keyword parameters
def opts(a, b = build(3, "o"), *rest, k: build(2, "kw"), **h)
  x = [a, b.size, rest.size, k.last]
  y = build(4, "y")
  x + [y.first, h.size]
end

# a frame its block keeps: a local the block reads, one it does not, and the parameters
def heap_frame(base)
  unused = build(10, "u")
  n = unused.size
  seen = build(3, "s")
  r = [1, 2, 3].map { |v| "#{seen[v - 1]}#{base}#{v}" }
  junk = build(10, "j")
  [n, r, junk.size, base]
end

class Base
  def run(x, y = "y")
    "#{x}#{y}" + build(2, "b").join
  end
end

class Derived < Base
  def run(x, y = "z")
    tmp = build(5, "t")
    s = tmp.size
    super + s.to_s
  end
end

def yielder(v)
  pre = build(8, "p")
  n = pre.size
  r = yield(v)
  post = build(8, "q")
  [n, r, post.first]
end

# a function with rescue and ensure (left alone by the analysis) calling functions that clear
def guarded(k)
  log = []
  begin
    a = build(6, "g")
    raise "boom" if k == 1
    log << a.last
  rescue => e
    log << e.message << build(2, "r").last
  ensure
    log << build(1, "e").first
  end
  log
end

def retried
  tries = 0
  begin
    tries += 1
    t = build(4, "t")
    raise "again" if tries < 3
    [tries, t.last]
  rescue
    retry
  end
end

def cases(v)
  r = case v
      when Integer then build(2, "i")
      when String then build(3, "s")
      else build(1, "x")
      end
  w = build(2, "w")
  [r.size, w.last]
end

def breaker
  i = 0
  acc = nil
  until false
    acc = build(3, "u#{i}")
    break if i == 4
    i += 1
  end
  acc
end

total = []
total << straight
total << loops(40)
total << opts(1)
total << opts(1, [9], 8, 7, k: ["z"], q: 1)
total << heap_frame("H")
total << Derived.new.run("x")
total << yielder(5) { |v| build(v, "y").last }
total << guarded(0) << guarded(1)
total << retried
total << cases(1) << cases("s") << cases(nil)
total << breaker
total
