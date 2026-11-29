class A
  def each_twice
    yield 1
    yield 2
    :done
  end
  def f = send(:each_twice) { |v| break v * 7 if v == 2; v }
end
A.new.f
