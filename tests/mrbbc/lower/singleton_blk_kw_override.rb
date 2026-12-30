# Break-assumption test: break from a block passed to a direct-bound singleton call must unwind to the caller,
# and wrong arity on a keyword singleton call must still raise ArgumentError.
class BusBreak
  def self.run_it
    yield 42
    :after
  end

  def self.strict_two(a, b)
    [a, b]
  end
end

r = BusBreak.run_it { |x| break x + 1 }
err = nil
begin
  BusBreak.strict_two(a: 1)
rescue ArgumentError => e
  err = e.class.to_s
end
[r, err]
