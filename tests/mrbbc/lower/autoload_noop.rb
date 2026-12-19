# Kernel#autoload and Module#autoload of a closed program (every source is compiled in): nothing is left to load, so the call
# is nil and no constant is registered. autoload? is always nil here (CRuby answers the registered path, so only an unregistered
# name is compared).
module Lib
  autoload :Thing, "lib/thing"
  def self.later = 1
end
autoload :Other, "other"
Lib.autoload :More, "more"
r = [Lib.later, Object.autoload?(:Nothing), Lib.autoload?(:Missing)]
r
