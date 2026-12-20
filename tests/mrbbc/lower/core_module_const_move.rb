module Moved; end
module Enumerable
  class SoleErr < StandardError; end
  Moved::SoleErr = remove_const(:SoleErr)
end
module Own
  LIMIT = 3
  KEEP = remove_const(:LIMIT)
  class Inner < StandardError; end
  KEPT = remove_const(:Inner)
end
[Moved::SoleErr.name, Moved::SoleErr.superclass, Own::KEEP, Own::KEPT.name, Own::KEPT.superclass]
