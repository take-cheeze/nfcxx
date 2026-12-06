# instance_exec with keyword arguments of a Method block (mrbbc_instance_exec_kw): the method's parameters check them; a method
# of no keyword parameters takes their hash as a positional argument, CRuby's ArgumentError for a method of none (the pinned
# mruby has no instance_exec).
class Step
  def call
    :never
  end
end
Object.new.instance_exec(b: 1, &Step.new.method(:call))
