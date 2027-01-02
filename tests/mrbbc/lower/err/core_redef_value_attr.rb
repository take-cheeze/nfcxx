# CORE_REDEF_LOWER: a core value holds no instance variable here: an attr_* of one is refused.
class Array
  attr_accessor :tag
end
a = [1]
a.tag = 2
a.tag
