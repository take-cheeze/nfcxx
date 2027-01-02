# CORE_REDEF_LOWER: Array.new runs no initialize of the program's: refused, not lowered to something else.
class Array
  def initialize(*)
    super()
    push(:mine)
  end
end
Array.new(2)
