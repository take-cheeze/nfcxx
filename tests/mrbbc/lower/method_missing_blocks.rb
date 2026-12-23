# A block or keyword call no method answers goes to the receiver's method_missing (ActionView's `@xml.div(xmlns: ...)`).
class X
  def method_missing(n, *a, &b) = b ? b.call("in #{n} #{a}") : "no block #{n} #{a}"
  def respond_to_missing?(*) = true
end
class W
  def method_missing(n, *a, k: 0, **r, &b) = "#{n} #{a} k=#{k} #{r} #{b && b.call(1)}"
  def respond_to_missing?(*) = true
end
class Y; def zork = 1; def div = 2; end
h = {}
def go
  X.new.div(a: 1) { |s| return "ret #{s}" }
  "no"
end
result = [
  X.new.div(x: 1) { |s| s },
  X.new.div { |s| s },
  X.new.div(x: 1),
  X.new.zork(1) { |s| s },
  X.new.zork(1, y: 2),
  W.new.div(k: 3, z: 4),
  W.new.zork(1, k: 3) { |v| v + 1 },
  X.new.div(**h) { |s| s },
  Y.new.zork,
  go,
  X.new.zork { break "brk" }
]
result
