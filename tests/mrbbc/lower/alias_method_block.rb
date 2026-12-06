# alias_method in a block of a class body and in a class method: the declaration acts on self's class
class Greeter
  def hello
    "hello"
  end
  def bye
    "bye"
  end
  [%i[hi hello], %i[ciao bye]].each { |new, old| alias_method new, old }
  [1].each { alias_method :hola, :hello }
  def self.alias_twice(name, old)
    alias_method name, old
    alias_method :"#{name}2", old
  end
end
Greeter.alias_twice(:hey, :hello)
g = Greeter.new
r = [g.hola, g.__send__(:hi), g.__send__(:ciao), g.__send__(:hey), g.__send__(:hey2)]
r
