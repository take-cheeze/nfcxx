# A method of more than 31 keyword parameters (ENTER holds 31): each local from the keywords, defaults in order, the errors.
class Req
  attr_reader :a
  def initialize(pos, req:,
    k1: nil,
    k2: nil,
    k3: nil,
    k4: nil,
    k5: nil,
    k6: nil,
    k7: nil,
    k8: nil,
    k9: nil,
    k10: nil,
    k11: nil,
    k12: nil,
    k13: nil,
    k14: nil,
    k15: nil,
    k16: nil,
    k17: nil,
    k18: nil,
    k19: nil,
    k20: nil,
    k21: nil,
    k22: nil,
    k23: nil,
    k24: nil,
    k25: nil,
    k26: nil,
    k27: nil,
    k28: nil,
    k29: nil,
    k30: nil,
    k31: nil,
    k32: nil,
    k33: nil,
    k34: nil,
    k35: nil,
    k36: nil,
    k37: nil,
    k38: nil,
    k39: nil,
    k40: nil,
    echo: k1, dflt: 1 + 1, &blk)
    @a = [pos, req, k1, k40, echo, dflt, blk ? blk.call : :none, __LINE__]
  end
end
def err
  yield
rescue ArgumentError => e
  e.message
end
result = [Req.new(1, req: 2).a, Req.new(1, req: 2, k1: 3, k40: 4) { :b }.a, err { Req.new(1) }, err { Req.new(1, req: 1, nope: 2) }, err { Req.new(1, req: 1, echo: 5) && Req.new(1, req: 1, echo: 5).a }]
result
