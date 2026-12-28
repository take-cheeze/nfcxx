class KwBox
  def initialize(v: 1)
    @v = v
  end

  def val(extra: 5)
    @v + extra
  end

  def self.make(v: 10)
    v * 2
  end
end

class ReqBox
  def val(req:)
    req
  end
end

class OpenBox
  def f
    1
  end
end

r = [KwBox.new(v: 37).val, KwBox.make]

begin
  ReqBox.new.val
rescue ArgumentError
  r << "req_kw_ok"
end

o = OpenBox.new
r << o.f
class OpenBox
  def f
    2
  end
end
r << o.f
r
