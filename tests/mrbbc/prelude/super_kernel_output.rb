# super to Kernel's warn, puts and print, from a module of the program and from one prepended to Kernel (prism's polyfill).
Kernel.prepend(Module.new {
  def warn(*msgs, uplevel: nil, category: nil)
    case uplevel
    when nil then super(*msgs)
    else super(*msgs, category: category)
    end
  end
})
module Loud
  def puts(*a) = super(:loud, *a)
  def print(a) = super(a, "\n")
end
class A
  include Loud
  def go
    print "x"
    p puts("c", "d")
    warn("a", "b")
  end
end
$stderr = $stdout
Kernel.warn("one", category: :deprecated)
Kernel.warn("two")
warn("three")
def x = warn("four", "five", uplevel: 0)
p x
A.new.go
def Kernel.puts(*a)
  print "own ", a.inspect, "\n"
end
Kernel.puts 1, 2
puts 3
