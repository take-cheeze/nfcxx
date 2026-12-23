# `extend Implementation; initialize` in a module body (MessageBus): the module's own initialize, from the extended module.
module Implementation
  def initialize
    @config = { on: true }
  end
  def config = @config
end
module Bus
  extend Implementation
  initialize
end
class Own
  include Implementation
end
result = [Bus.config, Own.new.config]
result
