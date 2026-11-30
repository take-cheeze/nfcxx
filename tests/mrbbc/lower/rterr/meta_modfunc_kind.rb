class MetaModfuncKind
  def m
    1
  end
  module_function(:m)
end
MetaModfuncKind.new.m
