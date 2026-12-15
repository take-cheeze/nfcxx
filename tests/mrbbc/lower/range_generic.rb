class V
  attr_reader :n

  def initialize(n)
    @n = n
  end

  def succ
    V.new(@n + 1)
  end

  def <=>(other)
    other.is_a?(V) ? @n <=> other.n : nil
  end

  def to_s
    "v#{@n}"
  end
end

def errs
  out = []
  begin
    "abc"["a".."b"]
  rescue TypeError => e
    out << e.class
  end
  begin
    (1.5..2.5).to_a
  rescue TypeError => e
    out << e.message
  end
  begin
    x = "a"
    1..x
  rescue ArgumentError => e
    out << e.message
  end
  begin
    [1, 2, 3].fill(0, "a".."b")
  rescue TypeError => e
    out << e.class
  end
  out
end

r = V.new(1)..V.new(3)
[r.map(&:to_s), r.include?(V.new(2)), r === V.new(5), r.min.to_s, r.max.to_s, r.to_s, r.count, errs]
