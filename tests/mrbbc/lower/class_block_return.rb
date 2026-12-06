# A return in a block whose home is a class body: CRuby's LocalJumpError where it is not in a lambda { } (the pinned mruby
# ends the class body instead, so the value is CRuby's, class_block_return.want), and a return from the lambda in one.
class A
  L = lambda { [1, 2, 3].each { |x| return x * 10 if x > 1 }; 0 }
  V = L.call
  M = lambda { return 7; 8 }.call
  N = [1, 2].map { |x| lambda { [x].each { |y| return y + 100 } }.call }
  R = begin
    [1].each { return 5 }
    :no
  rescue LocalJumpError => e
    [e.class, e.message]
  end
  E = begin
    [1].each { begin; return 5; ensure; $ens = :ran; end }
  rescue => e
    [$ens, e.class, e.message]
  end
  def self.keep(&b) = b
  P = keep { return 1 }
  def self.run_p
    P.call
    :no
  rescue => e
    [e.class, e.message]
  end
end
[A::V, A::M, A::N, A::R, A::E, A.run_p]
