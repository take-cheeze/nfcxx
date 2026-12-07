# prepend of a value that is not a module in a class body (mrbbc_prepend): TypeError (the pinned mruby's and CRuby's message).
module Loud; end
class P
  prepend Loud, 3
end
nil
