class FwdNew
  attr_reader :a, :b, :blk_val
  def initialize(a, b: 2, &blk)
    @a = a
    @b = b
    @blk_val = blk ? blk.call(a) : nil
  end
  def self.build(...)
    new(...)
  end
end

class String
  def str_info
    [size, valid_encoding?, encoding == Encoding::UTF_8]
  end
end

class ModMatch
  def self.match?(x)
    self === x
  end
end

class ExcSub < StandardError
  def bt_ok
    bt = backtrace
    bt.nil? || bt.is_a?(Array)
  end
end

inst = FwdNew.build(10, b: 20) { |x| x + 1 }
exc = ExcSub.new("err")
[inst.a, inst.b, inst.blk_val, "abc".str_info, ModMatch.match?(ModMatch.new), exc.bt_ok]
