class EnsureCall
  def self.run(&block)
    block.call
  ensure
    20.times { |i| [i, i.to_s] }
    $cleaned << :ensure
  end
  def self.rescued(&block)
    run(&block)
  rescue ArgumentError
    :caught
  end
  def self.override(&block)
    block.call
  ensure
    $cleaned << :override
    return :overridden
  end
end
def escape_ensure
  EnsureCall.run { return [:escaped, 42] }
  :unreachable
end
def escape_rescue
  EnsureCall.rescued { return :rescued_exit }
  :unreachable
end
def override_exit
  result = EnsureCall.override { return :escaped }
  [result, :continued]
end
$cleaned = []
result = [escape_ensure, escape_rescue, EnsureCall.run { break :broken }, override_exit]
[result, $cleaned]
