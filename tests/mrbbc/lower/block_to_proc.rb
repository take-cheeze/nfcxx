# &x of an object with to_proc and of a Hash, evaluated once before the call.
r = []
r << begin
  class Tp; def initialize; @n = 0; end; attr_reader :n; def to_proc; @n += 1; proc { |x| x * 3 }; end; end; t = Tp.new; [[1, 2].map(&t), t.n, 3.times.to_a.each_with_index.map(&t).size, t.n]
end
r << begin
  def tpy; yield 5; end; def tpb(&b) = b.call(6); [tpy(&Tp.new), tpb(&Tp.new), tpy(&{5 => :five}), tpb(&{6 => :six})]
end
r << begin
  class Tq; def to_proc = 5; end; begin; [1].map(&Tq.new); rescue TypeError => e; e.message; end
end
r << begin
  class Tr; def self.to_proc = ->(x) { x + 1 }; end; [[1, 2].map(&Tr), [3, 4].select(&{3 => true}), [1, 2].inject(&:+), {a: 1}.each(&proc { |k, v| k }).size]
end
r
