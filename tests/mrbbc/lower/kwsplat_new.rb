class C
  def initialize(a, k: 1)
    @v = a + k
  end

  def v
    @v
  end
end
h = {k: 5}
args = [3]
fixed = [C.new(1, **h).v, C.new(2, **{}).v]
splatted = [C.new(*args, k: 7).v, C.new(*args, **h).v, C.new(*args, **{}).v]
fixed + splatted
