# &b block parameters called with b.call: the block is yielded during the call, compared with CRuby.
module Bp
  def self.one(&b)
    b.call(3)
  end

  def self.nested(&b)
    b.call(b.call(1))
  end

  def self.pair(&b)
    b.call(1, 2)
  end

  def self.rescued(&b)
    begin
      b.call(1)
    rescue NoMethodError
      "rescued"
    end
  end
end
