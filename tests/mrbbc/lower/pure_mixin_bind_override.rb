# Break-assumption test: methods defined in a module (def or attr_reader) must NOT be statically bound past prepend/extend.
module OverrideMod
  attr_reader :label

  def compute_val(n)
    n + 100
  end
end

class BaseWorker
  prepend OverrideMod

  def initialize(label)
    @label = label
  end

  def compute_val(n)
    n + 1
  end
end

class PlainWorker
  def compute_val(n)
    n + 2
  end
end

a = BaseWorker.new("prep")
b = PlainWorker.new
b.extend(OverrideMod)
[a.label, a.compute_val(5), b.compute_val(5), PlainWorker.new.compute_val(5)]
