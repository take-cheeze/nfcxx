# ELEM_FACTS: methods of the main program with a builtin's name (Array#sample, Array#first), and what a self call of them answers.
class A
  def size = "A"
end

def sample = [A.new]
def first(x) = x ? [A.new] : "none"
p sample[0].size, first(true)[0].size, first(false)[0].size
sample[0].size
