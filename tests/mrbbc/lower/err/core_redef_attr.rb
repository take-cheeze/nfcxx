# CORE_REDEF: an attr_* of literal names in a reopened core class defines the method again (Array#size, by the accessor's reader).
class Array
  attr_accessor :size
end
[1].size
