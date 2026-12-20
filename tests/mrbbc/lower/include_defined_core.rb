module ReInclude
  def include(*modules)
    result = super(*modules)
    (@log ||= []) << modules.size
    result
  end

  def log
    @log
  end
end

module Tool
  def tool_name
    "tool"
  end
end

module Both
  extend ReInclude
end

class Hash
  include Tool
end

module Extra
  def extra
    :extra
  end
end

Both.send :include, Extra
class User
  include Both
end
[{}.tool_name, Hash.include?(Tool), Both.log, User.new.extra]
