# A class under BasicObject alone has no Object on its chain: a top-level def is not its instances' method, and a program
# with such a class binds no top-level call directly.
def helper = :helped
def run = helper
class Bare < BasicObject
  def run
    helper
  rescue ::NoMethodError, ::NameError
    :none
  end
end
class Full
  def run = helper
end
[run, Bare.new.run, Full.new.run]
