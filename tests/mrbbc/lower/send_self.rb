class A
  def sq(x) = x * x
  def go = [send(:sq, 3), __send__("sq", 4), public_send(:sq, 5)]
  def go2(n) = send(n, 6)
  def each_twice
    yield 1
    yield 2
  end
  def run_block = send(:each_twice) { |v| v * 10 }
  def ivs = [instance_variable_get(:@k), instance_variable_set(:@k, 8), instance_variable_get(:@k)]
  def cget = self.class.const_get(:LIMIT)
  LIMIT = 42
end
a = A.new
[a.go, a.go2(:sq), a.run_block, a.ivs, a.cget]
