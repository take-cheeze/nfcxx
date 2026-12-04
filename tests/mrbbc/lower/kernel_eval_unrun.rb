# Kernel#eval of a String compiles (a closed world raises NotImplementedError when it runs), so a program whose eval
# paths do not run works; optcarrot's --opt-cpu/--load-cpu paths are this shape
class Core
  def initialize(opt)
    if opt
      eval("def step = 2", nil, "(generated core)")
    end
    @n = [1, 2].map { |x| opt ? eval("x * 3") : x * 10 }
  end
  attr_reader :n
end
Core.new(false).n
