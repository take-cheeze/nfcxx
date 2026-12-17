# Enumerator#with_object, Enumerator#with_index fallback, self set_backtrace, and private_constant with user def

res1 = [10, 20, 30].lazy.with_object([]) { |x, acc| acc << x * 2 }
res2 = { a: 1, b: 2 }.lazy.with_object({}) { |(k, v), h| h[k] = v + 10 }

enum_a = [10, 20, 30].lazy
out_idx = []
ret_a = enum_a.with_index(5) { |x, i| out_idx << [x, i] }

class CustomErr < StandardError
  def initialize(msg)
    super(msg)
    set_backtrace(["custom.rb:1"])
  end
end

class OtherConstHolder
  def self.private_constant(*names)
    [:custom, names]
  end
end

class RealConstHolder
  SECRET = 42
  private_constant :SECRET
  def self.secret
    SECRET
  end
end

priv_err = begin
  RealConstHolder::SECRET
rescue NameError
  :name_error
end

[
  res1,
  res2,
  out_idx,
  ret_a.to_a,
  CustomErr.new("boom").backtrace,
  RealConstHolder.secret,
  priv_err
]
