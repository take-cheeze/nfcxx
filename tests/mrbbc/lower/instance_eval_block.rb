class EvalTarget
  def initialize
    @value = 10
  end

  def reader
    ->(*_args) { @value }
  end

  def escape(target)
    target.instance_eval { return @value }
    :unreachable
  end
end

first = EvalTarget.new
second = EvalTarget.new
delta = 7
same_receiver = second.instance_eval do |receiver|
  20.times { [] }
  @value += delta
  self.equal?(receiver)
end
reader = first.reader
rebound = second.instance_eval(&reader)
original = reader.call
broken = second.instance_eval { break @value + 1 }
[same_receiver, rebound, original, broken, first.escape(second), second.instance_eval(&:class) == EvalTarget]
