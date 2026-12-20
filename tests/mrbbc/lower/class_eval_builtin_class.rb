# class_eval and class_exec with a block value of a builtin class (ActiveSupport.on_load hooks run `base.class_eval(&block)`
# on Object or a core class): the block's self is the class
class MethodSet
  def class_eval(&block) = block
end
def run_hook(base, &block) = base.class_eval(&block)
def run_exec(base, x, &block) = base.class_exec(x, &block)
seen = []
run_hook(Object) { seen << self }
run_hook(Integer) { seen << (self == Integer) }
run_exec(String, 3) { |n| seen << [self, n] }
run_hook(Comparable) { seen << name }
seen
